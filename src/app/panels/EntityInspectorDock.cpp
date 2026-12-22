#include "EntityInspectorDock.hpp"
#include "patches/PatchKeys.h"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_set>

#include <QAbstractItemView>
#include <QBrush>
#include <QColor>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QPixmap>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

namespace dequake::app {

namespace {

using util::IsTrueFlag;
using util::NaturalLessIgnoreCase;
using util::ToLowerAscii;

constexpr int kRoleEntityIndex = Qt::UserRole;
constexpr int kRoleIsDeleted = Qt::UserRole + 1;
constexpr int kRoleIsRemapped = Qt::UserRole + 2;

QIcon MakeColorSwatchIcon(const glm::vec3& rgb) {
    QPixmap pm(10, 10);
    pm.fill(QColor::fromRgbF(
        std::clamp(rgb.r, 0.0f, 1.0f),
        std::clamp(rgb.g, 0.0f, 1.0f),
        std::clamp(rgb.b, 0.0f, 1.0f)));
    return QIcon(pm);
}

QString ToQString(std::string_view sv) {
    return QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size()));
}

QColor LinkColorQt(bsp::LogicLinkKind kind) {
    switch (kind) {
    case bsp::LogicLinkKind::Target:       return QColor(75, 225, 240);
    case bsp::LogicLinkKind::DeathTarget:  return QColor(255, 100, 90);
    case bsp::LogicLinkKind::PathTarget:   return QColor(95, 235, 125);
    case bsp::LogicLinkKind::CombatTarget: return QColor(255, 200, 75);
    case bsp::LogicLinkKind::KillTarget:   return QColor(240, 100, 225);
    case bsp::LogicLinkKind::Team:         return QColor(125, 175, 255);
    default:                               return QColor(210, 210, 215);
    }
}

QString LinkKeyDescription(const QString& key) {
    if (key == DEQ_KEY_TARGET) {
        return "Fires all entities whose targetname matches. Pick an existing channel (e.g. t6) or type your own name.";
    }
    if (key == DEQ_KEY_TARGETNAME) {
        return "Receiver ID for this entity. Multiple entities can share a targetname to activate together.";
    }
    if (key == DEQ_KEY_DEATHTARGET) {
        return "Fires matching targetname when this monster dies (often unlocks doors or spawns reinforcements).";
    }
    if (key == DEQ_KEY_PATHTARGET) {
        return "Patrol path_corner or special action targetname.";
    }
    if (key == DEQ_KEY_COMBATTARGET) {
        return "Point (point_combat) a monster moves to upon spotting the player.";
    }
    if (key == DEQ_KEY_KILLTARGET) {
        return "Removes all entities with matching targetname when activated.";
    }
    if (key == DEQ_KEY_TEAM) {
        return "Groups paired doors/platforms/trains so they move together.";
    }
    return "Channel name (any string without spaces or quotes).";
}

QString CleanChannelInput(QString raw) {
    const qsizetype sep = raw.indexOf(QString::fromUtf8("—"));
    if (sep >= 0) {
        raw = raw.left(sep);
    }
    raw = raw.trimmed();
    raw.remove('"');
    raw.replace(' ', '_');
    return raw;
}

bool IsLinkPropertyKey(std::string_view key) noexcept {
    return key == DEQ_KEY_TARGET ||
           key == DEQ_KEY_TARGETNAME ||
           key == DEQ_KEY_DEATHTARGET ||
           key == DEQ_KEY_PATHTARGET ||
           key == DEQ_KEY_COMBATTARGET ||
           key == DEQ_KEY_KILLTARGET ||
           key == DEQ_KEY_TEAM;
}

QString DispositionBadgeTag(patches::NpcDisposition disp) {
    switch (disp) {
    case patches::NpcDisposition::Hostile:  return " [HOSTILE]";
    case patches::NpcDisposition::Passive:  return " [PASSIVE]";
    case patches::NpcDisposition::Neutral:  return " [NEUTRAL]";
    case patches::NpcDisposition::Friendly: return " [FRIENDLY]";
    case patches::NpcDisposition::Default:
    default:                                return {};
    }
}

bool ShouldShowActorAppearance(const bsp::Entity* entity) {
    if (!entity || entity->index <= 0) {
        return false;
    }
    if (entity->brush_model_index.has_value() && *entity->brush_model_index > 0) {
        return false;
    }
    const std::string cls = ToLowerAscii(entity->classname);
    return cls.starts_with(DEQ_CLASS_MISC_ACTOR) ||
           cls.starts_with("info_player_") ||
           entity->FindProperty(DEQ_KEY_PLAYER_SKIN).has_value() ||
           entity->FindProperty(DEQ_KEY_ALT_SKIN).has_value() ||
           entity->FindProperty(DEQ_KEY_MODEL2).has_value() ||
           entity->FindProperty(DEQ_KEY_WEAPON_MODEL).has_value();
}

std::string InferActorModelDir(const bsp::Entity& entity) {
    if (const auto ps = entity.FindProperty(DEQ_KEY_PLAYER_SKIN)
                            ? entity.FindProperty(DEQ_KEY_PLAYER_SKIN)
                            : entity.FindProperty(DEQ_KEY_ALT_SKIN);
        ps && !ps->empty()) {
        const std::size_t slash = ps->find('/');
        if (slash != std::string_view::npos && slash > 0) {
            return util::ToLowerTrimmed(ps->substr(0, slash));
        }
    }
    const std::string cls = ToLowerAscii(entity.classname);
    const std::string_view prefix(DEQ_CLASS_ACTOR_PREFIX);
    if (cls.starts_with(prefix) && cls.size() > prefix.size()) {
        return cls.substr(prefix.size());
    }
    return "male";
}

} // namespace

EntityInspectorDock::EntityInspectorDock(QWidget* parent)
    : QDockWidget("Entity Inspector", parent) {
    setObjectName("EntityInspectorDock");
    setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    BuildUi();
}

void EntityInspectorDock::SetPlayerModelCatalog(const models::PlayerModelCatalog& catalog) {
    player_catalog_ = catalog;
    PopulateClassChoices();
    PopulateActorAppearanceControls(FindEntityByIndex(selected_entity_index_));
}

void EntityInspectorDock::BuildUi() {
    auto* root = new QWidget(this);
    auto* root_layout = new QVBoxLayout(root);
    root_layout->setContentsMargins(6, 6, 6, 6);
    root_layout->setSpacing(6);

    readonly_banner_ = new QLabel(
        "<span style='color:#ffd060;'><b>ORIGINAL MODE (Read-Only)</b> — switch to Patched to edit</span>",
        root);
    readonly_banner_->setWordWrap(true);
    readonly_banner_->setVisible(false);
    root_layout->addWidget(readonly_banner_);

    auto* splitter = new QSplitter(Qt::Vertical, root);

    // --- Верхняя часть: фильтр и список сущностей карты ---
    auto* list_panel = new QWidget(splitter);
    auto* list_layout = new QVBoxLayout(list_panel);
    list_layout->setContentsMargins(0, 0, 0, 0);
    list_layout->setSpacing(4);

    filter_edit_ = new QLineEdit(list_panel);
    filter_edit_->setPlaceholderText("Filter classname, target, REMAP, MOD, PASSIVE, BROKEN...");
    filter_edit_->setClearButtonEnabled(true);
    list_layout->addWidget(filter_edit_);

    count_label_ = new QLabel("Entities: 0", list_panel);
    list_layout->addWidget(count_label_);

    entity_list_ = new QListWidget(list_panel);
    entity_list_->setUniformItemSizes(true);
    list_layout->addWidget(entity_list_);

    // --- Нижняя часть: заголовок + вкладки Properties / Links / Patch ---
    auto* detail_panel = new QWidget(splitter);
    auto* detail_layout = new QVBoxLayout(detail_panel);
    detail_layout->setContentsMargins(0, 0, 0, 0);
    detail_layout->setSpacing(4);

    auto* header_row = new QHBoxLayout();
    header_row->setContentsMargins(0, 0, 0, 0);

    selected_header_label_ = new QLabel("No entity selected", detail_panel);
    selected_header_label_->setWordWrap(true);
    header_row->addWidget(selected_header_label_, 1);

    focus_button_ = new QPushButton("Focus (F)", detail_panel);
    focus_button_->setEnabled(false);
    header_row->addWidget(focus_button_);
    detail_layout->addLayout(header_row);

    model_status_label_ = new QLabel("", detail_panel);
    model_status_label_->setWordWrap(true);
    detail_layout->addWidget(model_status_label_);

    detail_tabs_ = new QTabWidget(detail_panel);

    // === Вкладка 1: Properties ===
    auto* props_tab = new QWidget(detail_tabs_);
    auto* props_layout = new QVBoxLayout(props_tab);
    props_layout->setContentsMargins(4, 4, 4, 4);
    props_layout->setSpacing(4);

    properties_table_ = new QTableWidget(0, 2, props_tab);
    properties_table_->setHorizontalHeaderLabels({ "Key", "Value" });
    properties_table_->verticalHeader()->setVisible(false);
    properties_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    properties_table_->horizontalHeader()->setStretchLastSection(true);
    properties_table_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    properties_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    properties_table_->setSelectionMode(QAbstractItemView::SingleSelection);
    properties_table_->setAlternatingRowColors(true);
    props_layout->addWidget(properties_table_, 1);

    // Быстрый выбор класса сущности из выпадающего списка
    auto* class_row = new QHBoxLayout();
    class_row->addWidget(new QLabel("Class:", props_tab));

    class_combo_ = new QComboBox(props_tab);
    class_combo_->setEditable(true);
    class_combo_->setInsertPolicy(QComboBox::NoInsert);
    class_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    class_combo_->setMinimumContentsLength(14);
    class_combo_->setToolTip("Pick entity classname from list or type custom class and press Enter");
    class_row->addWidget(class_combo_, 1);
    props_layout->addLayout(class_row);

    // Поштучная настройка поведения NPC
    auto* npc_row = new QHBoxLayout();
    npc_row->addWidget(new QLabel("NPC:", props_tab));

    npc_disposition_combo_ = new QComboBox(props_tab);
    npc_disposition_combo_->addItem("Default (vanilla)", "default");
    npc_disposition_combo_->addItem("Hostile (enemy)",   "hostile");
    npc_disposition_combo_->addItem("Passive (NPC)",     "passive");
    npc_disposition_combo_->addItem("Neutral",           "neutral");
    npc_disposition_combo_->addItem("Friendly (ally)",   "friendly");
    npc_disposition_combo_->setToolTip(
        "Per-entity NPC disposition (sets dequake_disposition; overrides Global Remap for this entity)");
    npc_row->addWidget(npc_disposition_combo_, 1);

    npc_immortal_check_ = new QCheckBox("Immortal", props_tab);
    npc_immortal_check_->setToolTip("Prevent damage to this NPC (dequake_immortal=1)");
    npc_row->addWidget(npc_immortal_check_);
    props_layout->addLayout(npc_row);

    // Контекстная панель скина и VWeap-оружия (автозаполняется из VFS PlayerModelCatalog)
    actor_appearance_widget_ = new QWidget(props_tab);
    auto* app_row = new QHBoxLayout(actor_appearance_widget_);
    app_row->setContentsMargins(0, 0, 0, 0);
    app_row->setSpacing(4);

    app_row->addWidget(new QLabel("Skin:", actor_appearance_widget_));
    actor_skin_combo_ = new QComboBox(actor_appearance_widget_);
    actor_skin_combo_->setEditable(true);
    actor_skin_combo_->setInsertPolicy(QComboBox::NoInsert);
    actor_skin_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    actor_skin_combo_->setMinimumContentsLength(10);
    actor_skin_combo_->setToolTip("Player model skin (sets player_skin, e.g. female/lotus)");
    app_row->addWidget(actor_skin_combo_, 1);

    app_row->addWidget(new QLabel("Wep:", actor_appearance_widget_));
    actor_weapon_combo_ = new QComboBox(actor_appearance_widget_);
    actor_weapon_combo_->setEditable(true);
    actor_weapon_combo_->setInsertPolicy(QComboBox::NoInsert);
    actor_weapon_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    actor_weapon_combo_->setMinimumContentsLength(10);
    actor_weapon_combo_->setToolTip("VWeap weapon model (sets model2; pick 'none' for unarmed)");
    app_row->addWidget(actor_weapon_combo_, 1);

    actor_appearance_widget_->setVisible(false);
    props_layout->addWidget(actor_appearance_widget_);

    auto* prop_edit_row = new QHBoxLayout();
    add_key_combo_ = new QComboBox(props_tab);
    add_key_combo_->setEditable(true);
    add_key_combo_->setMinimumWidth(96);
    add_key_combo_->addItems({
        DEQ_KEY_CLASSNAME, DEQ_KEY_ORIGIN, DEQ_KEY_ANGLE, DEQ_KEY_ANGLES,
        DEQ_KEY_DISPOSITION, DEQ_KEY_IMMORTAL, DEQ_KEY_PLAYER_SKIN, DEQ_KEY_MODEL2,
        DEQ_KEY_TARGET, DEQ_KEY_TARGETNAME, DEQ_KEY_DEATHTARGET,
        DEQ_KEY_PATHTARGET, DEQ_KEY_COMBATTARGET, DEQ_KEY_KILLTARGET,
        DEQ_KEY_TEAM, "spawnflags", DEQ_KEY_MODEL, DEQ_KEY_SKIN, "message", "delay", "wait"
    });
    prop_edit_row->addWidget(add_key_combo_);

    add_value_edit_ = new QLineEdit(props_tab);
    add_value_edit_->setPlaceholderText("Value...");
    prop_edit_row->addWidget(add_value_edit_, 1);

    set_prop_btn_ = new QPushButton("Set", props_tab);
    set_prop_btn_->setFixedWidth(40);
    prop_edit_row->addWidget(set_prop_btn_);

    del_prop_btn_ = new QPushButton("Del", props_tab);
    del_prop_btn_->setFixedWidth(40);
    del_prop_btn_->setToolTip("Remove selected property from entity");
    prop_edit_row->addWidget(del_prop_btn_);
    props_layout->addLayout(prop_edit_row);

    auto* ent_actions_row = new QHBoxLayout();
    move_here_btn_ = new QPushButton("Move Here", props_tab);
    move_here_btn_->setToolTip("Place entity onto the floor where camera is looking and match camera yaw");
    snap_floor_btn_ = new QPushButton("Floor", props_tab);
    snap_floor_btn_->setToolTip("Drop selected entity straight down onto the nearest BSP floor below it");
    duplicate_btn_ = new QPushButton("Dup", props_tab);
    duplicate_btn_->setToolTip("Duplicate selected entity onto the floor in front of camera");
    delete_ent_btn_ = new QPushButton("Delete", props_tab);
    delete_ent_btn_->setToolTip("Mark entity deleted in override patch");
    revert_ent_btn_ = new QPushButton("Revert", props_tab);
    revert_ent_btn_->setToolTip("Revert entity changes back to original BSP");

    ent_actions_row->addWidget(move_here_btn_);
    ent_actions_row->addWidget(snap_floor_btn_);
    ent_actions_row->addWidget(duplicate_btn_);
    ent_actions_row->addWidget(delete_ent_btn_);
    ent_actions_row->addWidget(revert_ent_btn_);
    props_layout->addLayout(ent_actions_row);

    detail_tabs_->addTab(props_tab, "Properties");

    // === Вкладка 2: Logic Links + Link Helper ===
    auto* links_tab = new QWidget(detail_tabs_);
    auto* links_layout = new QVBoxLayout(links_tab);
    links_layout->setContentsMargins(4, 4, 4, 4);
    links_layout->setSpacing(4);

    links_summary_label_ = new QLabel("Select an entity to inspect its logic links", links_tab);
    links_summary_label_->setWordWrap(true);
    links_layout->addWidget(links_summary_label_);

    links_list_ = new QListWidget(links_tab);
    links_list_->setUniformItemSizes(true);
    links_layout->addWidget(links_list_, 1);

    auto* helper_group = new QGroupBox("Link Helper (assign or reuse channel)", links_tab);
    auto* helper_layout = new QVBoxLayout(helper_group);
    helper_layout->setContentsMargins(6, 6, 6, 6);
    helper_layout->setSpacing(4);

    auto* helper_key_row = new QHBoxLayout();
    helper_key_row->addWidget(new QLabel("Field:", helper_group));
    link_key_combo_ = new QComboBox(helper_group);
    link_key_combo_->addItems({
        DEQ_KEY_TARGET, DEQ_KEY_TARGETNAME, DEQ_KEY_DEATHTARGET,
        DEQ_KEY_PATHTARGET, DEQ_KEY_COMBATTARGET, DEQ_KEY_KILLTARGET, DEQ_KEY_TEAM
    });
    helper_key_row->addWidget(link_key_combo_, 1);
    helper_layout->addLayout(helper_key_row);

    link_role_hint_label_ = new QLabel(LinkKeyDescription(DEQ_KEY_TARGET), helper_group);
    link_role_hint_label_->setWordWrap(true);
    link_role_hint_label_->setStyleSheet("color: #a8b0bc; font-size: 11px;");
    helper_layout->addWidget(link_role_hint_label_);

    link_channel_combo_ = new QComboBox(helper_group);
    link_channel_combo_->setEditable(true);
    link_channel_combo_->setInsertPolicy(QComboBox::NoInsert);
    link_channel_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    link_channel_combo_->setMinimumContentsLength(14);
    if (auto* le = link_channel_combo_->lineEdit()) {
        le->setPlaceholderText("Pick existing (e.g. t6) or type custom name...");
    }
    helper_layout->addWidget(link_channel_combo_);

    auto* helper_btn_row = new QHBoxLayout();
    link_new_id_btn_ = new QPushButton("New ID", helper_group);
    link_new_id_btn_->setToolTip("Generate a fresh unique channel name (deq_link_N)");
    link_apply_btn_ = new QPushButton("Apply", helper_group);
    link_apply_btn_->setToolTip("Set selected link property on the current entity");
    link_clear_btn_ = new QPushButton("Clear", helper_group);
    link_clear_btn_->setToolTip("Remove selected link property from the current entity");

    helper_btn_row->addWidget(link_new_id_btn_);
    helper_btn_row->addWidget(link_apply_btn_);
    helper_btn_row->addWidget(link_clear_btn_);
    helper_layout->addLayout(helper_btn_row);

    links_layout->addWidget(helper_group);

    links_tab_index_ = detail_tabs_->addTab(links_tab, "Links");

    // === Вкладка 3: Patch Changes ===
    auto* patch_tab = new QWidget(detail_tabs_);
    auto* patch_layout = new QVBoxLayout(patch_tab);
    patch_layout->setContentsMargins(4, 4, 4, 4);
    patch_layout->setSpacing(4);

    auto* spawn_row = new QHBoxLayout();
    spawn_class_combo_ = new QComboBox(patch_tab);
    spawn_class_combo_->setEditable(true);
    spawn_class_combo_->setInsertPolicy(QComboBox::NoInsert);
    spawn_row->addWidget(spawn_class_combo_, 1);

    spawn_here_btn_ = new QPushButton("+ Add Here", patch_tab);
    spawn_here_btn_->setToolTip("Add new entity on the floor where camera is looking");
    spawn_row->addWidget(spawn_here_btn_);
    patch_layout->addLayout(spawn_row);

    patch_summary_label_ = new QLabel("No override changes yet", patch_tab);
    patch_summary_label_->setWordWrap(true);
    patch_layout->addWidget(patch_summary_label_);

    patch_list_ = new QListWidget(patch_tab);
    patch_list_->setUniformItemSizes(true);
    patch_layout->addWidget(patch_list_, 1);

    auto* patch_btn_row = new QHBoxLayout();
    patch_jump_btn_ = new QPushButton("Select / Focus", patch_tab);
    patch_revert_restore_btn_ = new QPushButton("Revert / Restore", patch_tab);
    patch_btn_row->addWidget(patch_jump_btn_);
    patch_btn_row->addWidget(patch_revert_restore_btn_);
    patch_layout->addLayout(patch_btn_row);

    patch_tab_index_ = detail_tabs_->addTab(patch_tab, "Patch");

    detail_layout->addWidget(detail_tabs_, 1);

    splitter->addWidget(list_panel);
    splitter->addWidget(detail_panel);
    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 3);

    root_layout->addWidget(splitter);
    setWidget(root);

    PopulateClassChoices();

    // --- Подключение сигналов ---
    connect(filter_edit_, &QLineEdit::textChanged, this, &EntityInspectorDock::RebuildEntityList);

    connect(entity_list_, &QListWidget::currentItemChanged, this,
            [this](QListWidgetItem* current, QListWidgetItem* /*previous*/) {
                const int idx = current ? current->data(kRoleEntityIndex).toInt() : -1;
                selected_entity_index_ = idx;
                PopulateSelectedPanels(FindEntityByIndex(idx));
                emit entitySelected(idx);
            });

    connect(entity_list_, &QListWidget::itemDoubleClicked, this,
            [this](QListWidgetItem* item) {
                if (item) {
                    emit focusEntityRequested(item->data(kRoleEntityIndex).toInt());
                }
            });

    connect(focus_button_, &QPushButton::clicked, this, [this]() {
        if (selected_entity_index_ >= 0) {
            emit focusEntityRequested(selected_entity_index_);
        }
    });

    connect(properties_table_, &QTableWidget::currentCellChanged, this,
            [this](int row, int /*col*/, int /*prevRow*/, int /*prevCol*/) {
                if (row < 0) {
                    return;
                }
                const auto* k_item = properties_table_->item(row, 0);
                const auto* v_item = properties_table_->item(row, 1);
                if (k_item && v_item) {
                    add_key_combo_->setCurrentText(k_item->text());
                    add_value_edit_->setText(v_item->text());
                }
            });

    connect(properties_table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (read_only_ || !item || item->column() != 1 || selected_entity_index_ < 0) {
            return;
        }
        const auto* key_item = properties_table_->item(item->row(), 0);
        if (!key_item) {
            return;
        }
        const int ent_idx = selected_entity_index_;
        const QString key = key_item->text();
        const QString val = item->text();
        QTimer::singleShot(0, this, [this, ent_idx, key, val]() {
            emit propertySetRequested(ent_idx, key, val);
        });
    });

    auto apply_class_change = [this]() {
        if (read_only_ || selected_entity_index_ <= 0) {
            return;
        }
        const QString new_cls = class_combo_->currentText().trimmed();
        if (new_cls.isEmpty()) {
            return;
        }
        if (const auto* ent = FindEntityByIndex(selected_entity_index_);
            ent && ent->classname == new_cls.toStdString()) {
            return;
        }
        emit propertySetRequested(selected_entity_index_, DEQ_KEY_CLASSNAME, new_cls);
    };
    connect(class_combo_, QOverload<int>::of(&QComboBox::activated), this,
            [apply_class_change](int) { apply_class_change(); });
    if (auto* le = class_combo_->lineEdit()) {
        connect(le, &QLineEdit::returnPressed, this, apply_class_change);
    }

    connect(npc_disposition_combo_, QOverload<int>::of(&QComboBox::activated), this, [this](int idx) {
        if (read_only_ || selected_entity_index_ <= 0 || idx < 0) {
            return;
        }
        const QString disp = npc_disposition_combo_->itemData(idx).toString();
        emit npcDispositionChanged(selected_entity_index_, disp);
    });

    connect(npc_immortal_check_, &QCheckBox::toggled, this, [this](bool checked) {
        if (read_only_ || selected_entity_index_ <= 0) {
            return;
        }
        emit npcImmortalChanged(selected_entity_index_, checked);
    });

    // Выбор скина игрока (player_skin)
    connect(actor_skin_combo_, QOverload<int>::of(&QComboBox::activated), this, [this](int idx) {
        if (read_only_ || selected_entity_index_ <= 0 || idx < 0) {
            return;
        }
        const QString skin_val = actor_skin_combo_->itemData(idx).toString();
        if (skin_val.isEmpty()) {
            emit propertyRemoveRequested(selected_entity_index_, DEQ_KEY_PLAYER_SKIN);
        } else {
            emit propertySetRequested(selected_entity_index_, DEQ_KEY_PLAYER_SKIN, skin_val);
        }
    });
    if (auto* le = actor_skin_combo_->lineEdit()) {
        connect(le, &QLineEdit::returnPressed, this, [this]() {
            if (read_only_ || selected_entity_index_ <= 0) {
                return;
            }
            const QString raw = actor_skin_combo_->currentText().trimmed();
            if (raw.isEmpty() || raw == "<default>") {
                emit propertyRemoveRequested(selected_entity_index_, DEQ_KEY_PLAYER_SKIN);
            } else {
                emit propertySetRequested(selected_entity_index_, DEQ_KEY_PLAYER_SKIN, raw);
            }
        });
    }

    // Выбор VWeap-оружия (model2)
    connect(actor_weapon_combo_, QOverload<int>::of(&QComboBox::activated), this, [this](int idx) {
        if (read_only_ || selected_entity_index_ <= 0 || idx < 0) {
            return;
        }
        const QString wep_val = actor_weapon_combo_->itemData(idx).toString();
        if (wep_val.isEmpty()) {
            emit propertyRemoveRequested(selected_entity_index_, DEQ_KEY_MODEL2);
        } else {
            emit propertySetRequested(selected_entity_index_, DEQ_KEY_MODEL2, wep_val);
        }
    });
    if (auto* le = actor_weapon_combo_->lineEdit()) {
        connect(le, &QLineEdit::returnPressed, this, [this]() {
            if (read_only_ || selected_entity_index_ <= 0) {
                return;
            }
            const QString raw = actor_weapon_combo_->currentText().trimmed();
            if (raw.isEmpty() || raw == "<default>") {
                emit propertyRemoveRequested(selected_entity_index_, DEQ_KEY_MODEL2);
            } else if (raw.startsWith("none", Qt::CaseInsensitive) || raw == "-") {
                emit propertySetRequested(selected_entity_index_, DEQ_KEY_MODEL2, "none");
            } else {
                emit propertySetRequested(selected_entity_index_, DEQ_KEY_MODEL2, raw);
            }
        });
    }

    auto apply_quick_prop = [this]() {
        if (read_only_ || selected_entity_index_ < 0) {
            return;
        }
        const QString key = add_key_combo_->currentText().trimmed();
        if (key.isEmpty()) {
            return;
        }
        emit propertySetRequested(selected_entity_index_, key, add_value_edit_->text());
    };
    connect(set_prop_btn_, &QPushButton::clicked, this, apply_quick_prop);
    connect(add_value_edit_, &QLineEdit::returnPressed, this, apply_quick_prop);

    connect(del_prop_btn_, &QPushButton::clicked, this, [this]() {
        if (read_only_ || selected_entity_index_ < 0) {
            return;
        }
        QString key;
        const int row = properties_table_->currentRow();
        if (row >= 0) {
            if (const auto* k_item = properties_table_->item(row, 0)) {
                key = k_item->text();
            }
        } else {
            key = add_key_combo_->currentText().trimmed();
        }
        if (!key.isEmpty()) {
            emit propertyRemoveRequested(selected_entity_index_, key);
        }
    });

    connect(move_here_btn_, &QPushButton::clicked, this, [this]() {
        if (!read_only_ && selected_entity_index_ > 0) {
            emit moveToCameraRequested(selected_entity_index_);
        }
    });
    connect(snap_floor_btn_, &QPushButton::clicked, this, [this]() {
        if (!read_only_ && selected_entity_index_ > 0) {
            emit snapToFloorRequested(selected_entity_index_);
        }
    });
    connect(duplicate_btn_, &QPushButton::clicked, this, [this]() {
        if (!read_only_ && selected_entity_index_ > 0) {
            emit duplicateEntityRequested(selected_entity_index_);
        }
    });
    connect(delete_ent_btn_, &QPushButton::clicked, this, [this]() {
        if (!read_only_ && selected_entity_index_ > 0) {
            emit deleteEntityRequested(selected_entity_index_);
        }
    });
    connect(revert_ent_btn_, &QPushButton::clicked, this, [this]() {
        if (!read_only_ && selected_entity_index_ >= 0) {
            emit revertEntityRequested(selected_entity_index_);
        }
    });

    connect(links_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (!item) {
            return;
        }
        const int target_idx = item->data(kRoleEntityIndex).toInt();
        if (target_idx >= 0) {
            SelectEntity(target_idx);
            emit entitySelected(target_idx);
            emit focusEntityRequested(target_idx);
        }
    });

    connect(link_key_combo_, &QComboBox::currentTextChanged, this, [this](const QString& key) {
        link_role_hint_label_->setText(LinkKeyDescription(key));
        PopulateLinkHelper(FindEntityByIndex(selected_entity_index_));
    });
    connect(link_channel_combo_, QOverload<int>::of(&QComboBox::activated), this, [this](int idx) {
        if (idx < 0) {
            return;
        }
        const QString pure_name = link_channel_combo_->itemData(idx, Qt::UserRole).toString();
        if (!pure_name.isEmpty()) {
            QTimer::singleShot(0, this, [this, pure_name]() {
                link_channel_combo_->setEditText(pure_name);
            });
        }
    });
    if (auto* le = link_channel_combo_->lineEdit()) {
        connect(le, &QLineEdit::returnPressed, this, &EntityInspectorDock::ApplyLinkHelper);
    }
    connect(link_new_id_btn_, &QPushButton::clicked, this, &EntityInspectorDock::GenerateUniqueLinkName);
    connect(link_apply_btn_, &QPushButton::clicked, this, &EntityInspectorDock::ApplyLinkHelper);
    connect(link_clear_btn_, &QPushButton::clicked, this, [this]() {
        if (read_only_ || selected_entity_index_ < 0) {
            return;
        }
        const QString key = link_key_combo_->currentText().trimmed();
        if (!key.isEmpty()) {
            emit propertyRemoveRequested(selected_entity_index_, key);
        }
    });

    connect(spawn_here_btn_, &QPushButton::clicked, this, [this]() {
        if (read_only_) {
            return;
        }
        const QString cls = spawn_class_combo_->currentText().trimmed();
        if (!cls.isEmpty()) {
            emit addEntityAtCameraRequested(cls);
        }
    });

    auto jump_patch_item = [this](QListWidgetItem* item) {
        if (!item || item->data(kRoleIsDeleted).toBool()) {
            return;
        }
        const int idx = item->data(kRoleEntityIndex).toInt();
        if (idx >= 0) {
            SelectEntity(idx);
            emit entitySelected(idx);
            emit focusEntityRequested(idx);
        }
    };
    connect(patch_list_, &QListWidget::itemDoubleClicked, this, jump_patch_item);
    connect(patch_jump_btn_, &QPushButton::clicked, this, [this, jump_patch_item]() {
        jump_patch_item(patch_list_->currentItem());
    });
    connect(patch_revert_restore_btn_, &QPushButton::clicked, this, [this]() {
        if (read_only_) {
            return;
        }
        const auto* item = patch_list_->currentItem();
        if (!item || item->data(kRoleIsRemapped).toBool()) {
            return;
        }
        const int idx = item->data(kRoleEntityIndex).toInt();
        if (item->data(kRoleIsDeleted).toBool()) {
            emit restoreDeletedEntityRequested(idx);
        } else {
            emit revertEntityRequested(idx);
        }
    });

    UpdateEditButtonsState(nullptr);
}

void EntityInspectorDock::PopulateClassChoices() {
    std::unordered_set<std::string> seen;
    std::vector<std::string> classes;

    auto add_class = [&](std::string_view raw) {
        const std::string lower = ToLowerAscii(raw);
        if (!lower.empty() && lower != DEQ_CLASS_WORLDSPAWN && seen.insert(lower).second) {
            classes.push_back(lower);
        }
    };

    for (const auto& cls : registry_.KnownClassnames()) {
        add_class(cls);
    }
    for (const auto& pm : player_catalog_.Models()) {
        add_class(std::string(DEQ_CLASS_ACTOR_PREFIX) + pm.name);
    }
    if (!player_catalog_.Empty()) {
        add_class(DEQ_CLASS_MISC_ACTOR);
    }
    for (const auto& ent : entities_) {
        add_class(ent.classname);
    }

    std::sort(classes.begin(), classes.end());

    const QString prev_class = class_combo_->currentText();
    const QString prev_spawn = spawn_class_combo_->currentText();

    QSignalBlocker b1(class_combo_);
    QSignalBlocker b2(spawn_class_combo_);
    class_combo_->clear();
    spawn_class_combo_->clear();

    for (const auto& cls : classes) {
        const QString q = QString::fromStdString(cls);
        class_combo_->addItem(q);
        spawn_class_combo_->addItem(q);
    }

    class_combo_->setEditText(prev_class);
    if (!prev_spawn.isEmpty()) {
        spawn_class_combo_->setEditText(prev_spawn);
    } else if (const int soldier_idx = spawn_class_combo_->findText("monster_soldier_light"); soldier_idx >= 0) {
        spawn_class_combo_->setCurrentIndex(soldier_idx);
    } else if (spawn_class_combo_->count() > 0) {
        spawn_class_combo_->setCurrentIndex(0);
    }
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

    if (!preserve_selection || FindEntityByIndex(selected_entity_index_) == nullptr) {
        selected_entity_index_ = -1;
    }

    PopulateClassChoices();
    RebuildEntityList();
    PopulatePatchSummaryList();
    PopulateSelectedPanels(FindEntityByIndex(selected_entity_index_));
}

void EntityInspectorDock::SetEntities(
    const std::vector<bsp::Entity>& entities,
    const config::EntityDefRegistry& registry) {
    patches::AppliedEntitySet simple;
    simple.active_entities = entities;
    SetSceneState(simple, bsp::EntityLogicGraph{}, registry, true, false);
}

void EntityInspectorDock::UpdateEntityBoxes(const std::vector<config::EntityBox>& boxes) {
    boxes_by_entity_.clear();
    boxes_by_entity_.reserve(boxes.size());
    for (const auto& b : boxes) {
        boxes_by_entity_[b.entity_index] = b;
    }
    RebuildEntityList();
    PopulateSelectedPanels(FindEntityByIndex(selected_entity_index_));
}

void EntityInspectorDock::Clear() {
    entities_.clear();
    deleted_entities_.clear();
    status_by_index_.clear();
    boxes_by_entity_.clear();
    graph_ = {};
    selected_entity_index_ = -1;
    readonly_banner_->setVisible(false);

    {
        QSignalBlocker blocker(entity_list_);
        entity_list_->clear();
    }
    count_label_->setText("Entities: 0");
    PopulatePatchSummaryList();
    PopulateSelectedPanels(nullptr);
}

void EntityInspectorDock::SelectEntity(int entity_index) {
    selected_entity_index_ = entity_index;
    const bsp::Entity* found = FindEntityByIndex(entity_index);
    PopulateSelectedPanels(found);

    QSignalBlocker blocker(entity_list_);
    if (entity_index < 0) {
        entity_list_->clearSelection();
        entity_list_->setCurrentItem(nullptr);
        return;
    }

    for (int row = 0; row < entity_list_->count(); ++row) {
        auto* item = entity_list_->item(row);
        if (item && item->data(kRoleEntityIndex).toInt() == entity_index) {
            entity_list_->setCurrentItem(item);
            entity_list_->scrollToItem(item, QAbstractItemView::EnsureVisible);
            return;
        }
    }

    entity_list_->clearSelection();
}

void EntityInspectorDock::RebuildEntityList() {
    QSignalBlocker blocker(entity_list_);
    entity_list_->clear();

    const QString needle = filter_edit_->text().trimmed();
    int shown = 0;
    QListWidgetItem* to_select = nullptr;

    for (const auto& ent : entities_) {
        const QString cls = QString::fromStdString(ent.classname.empty() ? "<unnamed>" : ent.classname);
        const QString idx_str = patches::MapOverridePatch::IsAddedEntityIndex(ent.index)
                                    ? QString("+%1").arg(ent.index - patches::kAddedEntityIndexBase)
                                    : QString("#%1").arg(ent.index);

        QString label = QString("%1  %2").arg(idx_str, cls);
        if (const auto tn = ent.FindProperty(DEQ_KEY_TARGETNAME)) {
            label += QString("  [tn:%1]").arg(ToQString(*tn));
        }
        if (const auto tg = ent.FindProperty(DEQ_KEY_TARGET)) {
            label += QString("  -> %1").arg(ToQString(*tg));
        }

        if (const auto disp_prop = ent.FindProperty(DEQ_KEY_DISPOSITION)) {
            label += DispositionBadgeTag(patches::ParseNpcDisposition(*disp_prop));
        }
        if (const auto imm_prop = ent.FindProperty(DEQ_KEY_IMMORTAL); imm_prop && IsTrueFlag(*imm_prop)) {
            label += " [IMM]";
        }

        const auto pstatus = PatchStatusOf(ent.index);
        if (pstatus == patches::EntityPatchStatus::Modified) {
            label += "  [MOD]";
        } else if (pstatus == patches::EntityPatchStatus::Added) {
            label += "  [ADD]";
        } else if (pstatus == patches::EntityPatchStatus::Remapped) {
            label += "  [REMAP]";
        }

        const bool has_broken = graph_.broken_by_entity.contains(ent.index);
        if (has_broken) {
            label += "  [BROKEN]";
        }

        const config::EntityBox* box = FindBoxByEntityIndex(ent.index);
        bool is_missing_model = false;
        if (box) {
            if (box->model_state == config::EntityModelState::Missing) {
                label += "  [MISSING]";
                is_missing_model = true;
            } else if (box->model_state == config::EntityModelState::NoModel && !box->is_brush) {
                label += "  [BOX]";
            }
        }

        if (!needle.isEmpty()) {
            bool matched = label.contains(needle, Qt::CaseInsensitive);
            if (!matched && box && !box->model_status_note.empty()) {
                matched = QString::fromStdString(box->model_status_note).contains(needle, Qt::CaseInsensitive);
            }
            if (!matched) {
                for (const auto& [k, v] : ent.properties) {
                    if (QString::fromStdString(k).contains(needle, Qt::CaseInsensitive) ||
                        QString::fromStdString(v).contains(needle, Qt::CaseInsensitive)) {
                        matched = true;
                        break;
                    }
                }
            }
            if (!matched) {
                continue;
            }
        }

        const bool is_brush = ent.brush_model_index.has_value() && *ent.brush_model_index > 0;
        const auto def = registry_.Resolve(ent.classname, is_brush);
        const glm::vec3 swatch = is_missing_model ? glm::vec3(1.0f, 0.22f, 0.78f) : def.color;

        auto* item = new QListWidgetItem(MakeColorSwatchIcon(swatch), label, entity_list_);
        item->setData(kRoleEntityIndex, ent.index);

        if (is_missing_model || has_broken) {
            item->setForeground(QBrush(QColor(235, 95, 195)));
        } else if (pstatus == patches::EntityPatchStatus::Added) {
            item->setForeground(QBrush(QColor(80, 230, 130)));
        } else if (pstatus == patches::EntityPatchStatus::Modified) {
            item->setForeground(QBrush(QColor(255, 195, 75)));
        } else if (pstatus == patches::EntityPatchStatus::Remapped) {
            item->setForeground(QBrush(QColor(95, 205, 245)));
        }

        ++shown;
        if (ent.index == selected_entity_index_) {
            to_select = item;
        }
    }

    if (to_select) {
        entity_list_->setCurrentItem(to_select);
    }

    count_label_->setText(
        QString("Entities: %1 / %2 (deleted: %3)")
            .arg(shown)
            .arg(entities_.size())
            .arg(deleted_entities_.size()));
}

void EntityInspectorDock::PopulateSelectedPanels(const bsp::Entity* entity) {
    PopulatePropertiesTable(entity);
    PopulateNpcControls(entity);
    PopulateActorAppearanceControls(entity);
    PopulateLinksList(entity);
    PopulateLinkHelper(entity);
    UpdateEditButtonsState(entity);
}

void EntityInspectorDock::PopulateNpcControls(const bsp::Entity* entity) {
    QSignalBlocker b0(class_combo_);
    QSignalBlocker b1(npc_disposition_combo_);
    QSignalBlocker b2(npc_immortal_check_);

    if (!entity) {
        class_combo_->setEditText("");
        npc_disposition_combo_->setCurrentIndex(0);
        npc_immortal_check_->setChecked(false);
        return;
    }

    class_combo_->setEditText(QString::fromStdString(entity->classname));

    patches::NpcDisposition disp = patches::NpcDisposition::Default;
    if (const auto v = entity->FindProperty(DEQ_KEY_DISPOSITION)) {
        disp = patches::ParseNpcDisposition(*v);
    }
    const auto dname = patches::NpcDispositionName(disp);
    const int idx = npc_disposition_combo_->findData(ToQString(dname));
    npc_disposition_combo_->setCurrentIndex(idx >= 0 ? idx : 0);

    bool immortal = false;
    if (const auto imm = entity->FindProperty(DEQ_KEY_IMMORTAL)) {
        immortal = IsTrueFlag(*imm);
    }
    npc_immortal_check_->setChecked(immortal);
}

void EntityInspectorDock::PopulateActorAppearanceControls(const bsp::Entity* entity) {
    const bool show = ShouldShowActorAppearance(entity);
    actor_appearance_widget_->setVisible(show);
    if (!show || !entity) {
        return;
    }

    const std::string model_dir = InferActorModelDir(*entity);
    const auto* primary_pm = player_catalog_.FindByName(model_dir);

    // 1. Список скинов (сначала скины текущей модели, затем остальные модели из VFS)
    {
        QSignalBlocker blocker(actor_skin_combo_);
        actor_skin_combo_->clear();
        actor_skin_combo_->addItem("<default>", QString{});

        if (primary_pm) {
            for (const auto& s : primary_pm->skins) {
                const QString q = QString::fromStdString(s);
                actor_skin_combo_->addItem(q, q);
            }
        }
        for (const auto& pm : player_catalog_.Models()) {
            if (primary_pm && pm.name == primary_pm->name) {
                continue;
            }
            for (const auto& s : pm.skins) {
                const QString q = QString::fromStdString(s);
                actor_skin_combo_->addItem(q, q);
            }
        }

        const auto cur_skin = entity->FindProperty(DEQ_KEY_PLAYER_SKIN)
                                  ? entity->FindProperty(DEQ_KEY_PLAYER_SKIN)
                                  : entity->FindProperty(DEQ_KEY_ALT_SKIN);
        if (cur_skin && !cur_skin->empty()) {
            const QString qcur = QString::fromStdString(util::ToLowerTrimmed(*cur_skin));
            const int found = actor_skin_combo_->findData(qcur);
            if (found >= 0) {
                actor_skin_combo_->setCurrentIndex(found);
            } else {
                actor_skin_combo_->setEditText(qcur);
            }
        } else {
            actor_skin_combo_->setCurrentIndex(0);
        }
    }

    // 2. Список VWeap-оружия для текущей папки модели
    {
        QSignalBlocker blocker(actor_weapon_combo_);
        actor_weapon_combo_->clear();
        actor_weapon_combo_->addItem("<default>", QString{});
        actor_weapon_combo_->addItem("none (unarmed)", QString("none"));

        if (primary_pm) {
            for (const auto& w : primary_pm->weapons) {
                const QString full_path = QString::fromStdString(w);
                const QString short_name = ToQString(util::FileName(w));
                actor_weapon_combo_->addItem(short_name, full_path);
            }
        }

        const auto cur_wep = entity->FindProperty(DEQ_KEY_MODEL2)
                                 ? entity->FindProperty(DEQ_KEY_MODEL2)
                                 : entity->FindProperty(DEQ_KEY_WEAPON_MODEL);
        if (cur_wep && !cur_wep->empty()) {
            if (util::IsNoneSentinel(*cur_wep)) {
                actor_weapon_combo_->setCurrentIndex(1);
            } else {
                const QString qcur = QString::fromStdString(util::NormalizeVirtualPath(*cur_wep));
                const int found = actor_weapon_combo_->findData(qcur);
                if (found >= 0) {
                    actor_weapon_combo_->setCurrentIndex(found);
                } else {
                    actor_weapon_combo_->setEditText(qcur);
                }
            }
        } else {
            actor_weapon_combo_->setCurrentIndex(0);
        }
    }
}

QString EntityInspectorDock::BuildChannelTooltip(
    std::string_view prop_key,
    std::string_view channel_name) const {
    if (!IsLinkPropertyKey(prop_key) || channel_name.empty()) {
        return {};
    }

    const std::string target_lower = ToLowerAscii(channel_name);
    QStringList matched;

    if (prop_key == DEQ_KEY_TEAM) {
        for (const auto& ent : entities_) {
            if (const auto tv = ent.FindProperty(DEQ_KEY_TEAM); tv && ToLowerAscii(*tv) == target_lower) {
                matched.push_back(DescribeEntityBrief(ent.index));
            }
        }
        return matched.isEmpty()
                   ? QString("Team \"%1\" (no paired entities)").arg(ToQString(channel_name))
                   : QString("Team \"%1\" members:\n%2").arg(ToQString(channel_name), matched.join('\n'));
    }

    if (prop_key == DEQ_KEY_TARGETNAME) {
        for (const auto& link : graph_.links) {
            if (link.kind != bsp::LogicLinkKind::Team && ToLowerAscii(link.target_name) == target_lower) {
                const QString entry = QString("%1 (%2)")
                .arg(DescribeEntityBrief(link.source_entity_index))
                    .arg(ToQString(bsp::LogicLinkKindName(link.kind)));
                if (!matched.contains(entry)) {
                    matched.push_back(entry);
                }
            }
        }
        return matched.isEmpty()
                   ? QString("Receiver \"%1\" (currently not triggered by any entity)").arg(ToQString(channel_name))
                   : QString("Receiver \"%1\" is triggered by:\n%2").arg(ToQString(channel_name), matched.join('\n'));
    }

    for (const auto& ent : entities_) {
        if (const auto tn = ent.FindProperty(DEQ_KEY_TARGETNAME); tn && ToLowerAscii(*tn) == target_lower) {
            matched.push_back(DescribeEntityBrief(ent.index));
        }
    }
    return matched.isEmpty()
               ? QString("Channel \"%1\" — BROKEN (no entity with this targetname)").arg(ToQString(channel_name))
               : QString("Channel \"%1\" activates:\n%2").arg(ToQString(channel_name), matched.join('\n'));
}

void EntityInspectorDock::PopulatePropertiesTable(const bsp::Entity* entity) {
    QSignalBlocker blocker(properties_table_);
    properties_table_->setRowCount(0);

    if (!entity) {
        selected_header_label_->setText("No entity selected (LMB on model or AABB)");
        model_status_label_->setText("");
        focus_button_->setEnabled(false);
        return;
    }

    const bool is_brush = entity->brush_model_index.has_value() && *entity->brush_model_index > 0;
    const auto def = registry_.Resolve(entity->classname, is_brush);
    const QString cat = ToQString(config::EntityCategoryName(def.category));
    const auto pstatus = PatchStatusOf(entity->index);

    QString badge;
    if (pstatus == patches::EntityPatchStatus::Modified) {
        badge = " <span style='color:#ffc34b;'>[MODIFIED]</span>";
    } else if (pstatus == patches::EntityPatchStatus::Added) {
        badge = " <span style='color:#50e682;'>[ADDED]</span>";
    } else if (pstatus == patches::EntityPatchStatus::Remapped) {
        badge = " <span style='color:#5fcdf5;'>[REMAPPED]</span>";
    }

    const QString idx_txt = patches::MapOverridePatch::IsAddedEntityIndex(entity->index)
                                ? QString("+%1").arg(entity->index - patches::kAddedEntityIndexBase)
                                : QString("#%1").arg(entity->index);

    selected_header_label_->setText(
        QString("<b>%1 %2</b> [%3]%4")
            .arg(idx_txt)
            .arg(QString::fromStdString(entity->classname).toHtmlEscaped())
            .arg(cat)
            .arg(badge));

    if (const auto* box = FindBoxByEntityIndex(entity->index)) {
        const QString note = QString::fromStdString(box->model_status_note).toHtmlEscaped();
        switch (box->model_state) {
        case config::EntityModelState::Loaded:
            model_status_label_->setText(
                QString("<span style='color:#4ec970;'><b>[MODEL OK]</b></span> %1").arg(note));
            break;
        case config::EntityModelState::Missing:
            model_status_label_->setText(
                QString("<span style='color:#ff4dc4;'><b>[MODEL MISSING]</b></span> %1").arg(note));
            break;
        case config::EntityModelState::NoModel:
            model_status_label_->setText(
                QString("<span style='color:#b8b8c0;'><b>[NO MODEL — AABB]</b></span> %1").arg(note));
            break;
        case config::EntityModelState::Pending:
        default:
            model_status_label_->setText("<span style='color:#d0b850;'><b>[PENDING]</b></span>");
            break;
        }
    } else {
        model_status_label_->setText("<span style='color:#9a9aa4;'>[NO SPATIAL BOX]</span>");
    }

    const bool has_spatial_pos = entity->origin.has_value() || is_brush;
    focus_button_->setEnabled(has_spatial_pos);

    properties_table_->setRowCount(static_cast<int>(entity->properties.size()));
    for (std::size_t i = 0; i < entity->properties.size(); ++i) {
        const auto& [key, val] = entity->properties[i];
        const int row = static_cast<int>(i);

        auto* key_item = new QTableWidgetItem(QString::fromStdString(key));
        key_item->setFlags(key_item->flags() & ~Qt::ItemIsEditable);

        auto* val_item = new QTableWidgetItem(QString::fromStdString(val));
        if (read_only_) {
            val_item->setFlags(val_item->flags() & ~Qt::ItemIsEditable);
        }

        if (IsLinkPropertyKey(key)) {
            const QString tip = BuildChannelTooltip(key, val);
            key_item->setToolTip(tip);
            val_item->setToolTip(tip);
        } else if (key == DEQ_KEY_DISPOSITION) {
            const QString tip = "NPC AI behavior: default | hostile | passive | neutral | friendly";
            key_item->setToolTip(tip);
            val_item->setToolTip(tip);
        } else if (key == DEQ_KEY_IMMORTAL) {
            const QString tip = "Set to 1 to make this NPC immune to damage";
            key_item->setToolTip(tip);
            val_item->setToolTip(tip);
        } else if (key == DEQ_KEY_PLAYER_SKIN) {
            const QString tip = "Player skin for misc_actor (format: model/skin, e.g. female/lotus)";
            key_item->setToolTip(tip);
            val_item->setToolTip(tip);
        }

        properties_table_->setItem(row, 0, key_item);
        properties_table_->setItem(row, 1, val_item);
    }
}

void EntityInspectorDock::PopulateLinksList(const bsp::Entity* entity) {
    links_list_->clear();

    if (!entity) {
        for (const auto& b : graph_.broken_links) {
            const QString label = QString("[BROKEN %1] %2 -> \"%3\" (missing)")
            .arg(ToQString(bsp::LogicLinkKindName(b.kind)))
                .arg(DescribeEntityBrief(b.source_entity_index))
                .arg(QString::fromStdString(b.missing_target_name));
            auto* item = new QListWidgetItem(label, links_list_);
            item->setData(kRoleEntityIndex, b.source_entity_index);
            item->setForeground(QBrush(QColor(255, 95, 195)));
        }

        links_summary_label_->setText(
            QString("Map graph: %1 links, %2 broken (select entity to filter)")
                .arg(graph_.links.size())
                .arg(graph_.broken_links.size()));
        if (links_tab_index_ >= 0) {
            detail_tabs_->setTabText(
                links_tab_index_,
                graph_.broken_links.empty()
                    ? QString("Links (%1)").arg(graph_.links.size())
                    : QString("Links (%1!)").arg(graph_.broken_links.size()));
        }
        return;
    }

    std::size_t out_count = 0;
    std::size_t in_count = 0;
    std::size_t broken_count = 0;

    if (const auto it = graph_.outgoing_by_entity.find(entity->index); it != graph_.outgoing_by_entity.end()) {
        out_count = it->second.size();
        for (std::size_t edge_idx : it->second) {
            const auto& link = graph_.links[edge_idx];
            const QString label = QString("[OUT %1] -> %2  (\"%3\")")
                                      .arg(ToQString(bsp::LogicLinkKindName(link.kind)))
                                      .arg(DescribeEntityBrief(link.target_entity_index))
                                      .arg(QString::fromStdString(link.target_name));
            auto* item = new QListWidgetItem(label, links_list_);
            item->setData(kRoleEntityIndex, link.target_entity_index);
            item->setForeground(QBrush(LinkColorQt(link.kind)));
        }
    }

    if (const auto it = graph_.incoming_by_entity.find(entity->index); it != graph_.incoming_by_entity.end()) {
        in_count = it->second.size();
        for (std::size_t edge_idx : it->second) {
            const auto& link = graph_.links[edge_idx];
            const QString label = QString("[IN %1] <- %2  (\"%3\")")
                                      .arg(ToQString(bsp::LogicLinkKindName(link.kind)))
                                      .arg(DescribeEntityBrief(link.source_entity_index))
                                      .arg(QString::fromStdString(link.target_name));
            auto* item = new QListWidgetItem(label, links_list_);
            item->setData(kRoleEntityIndex, link.source_entity_index);
            item->setForeground(QBrush(LinkColorQt(link.kind)));
        }
    }

    if (const auto it = graph_.broken_by_entity.find(entity->index); it != graph_.broken_by_entity.end()) {
        broken_count = it->second.size();
        for (std::size_t b_idx : it->second) {
            const auto& b = graph_.broken_links[b_idx];
            const QString label = QString("[BROKEN %1] -> \"%2\" (not found)")
                                      .arg(ToQString(bsp::LogicLinkKindName(b.kind)))
                                      .arg(QString::fromStdString(b.missing_target_name));
            auto* item = new QListWidgetItem(label, links_list_);
            item->setData(kRoleEntityIndex, -1);
            item->setForeground(QBrush(QColor(255, 95, 195)));
        }
    }

    links_summary_label_->setText(
        QString("Out: %1 | In: %2 | Broken: %3  (double-click to jump)")
            .arg(out_count)
            .arg(in_count)
            .arg(broken_count));

    if (links_tab_index_ >= 0) {
        const std::size_t total = out_count + in_count + broken_count;
        detail_tabs_->setTabText(
            links_tab_index_,
            broken_count > 0
                ? QString("Links (%1!)").arg(total)
                : QString("Links (%1)").arg(total));
    }
}

void EntityInspectorDock::PopulateLinkHelper(const bsp::Entity* entity) {
    const QString active_key = link_key_combo_->currentText();
    const bool is_team = (active_key == DEQ_KEY_TEAM);
    const bool is_receiver = (active_key == DEQ_KEY_TARGETNAME);

    struct ChannelInfo {
        std::string canonical_name;
        QStringList members;
        bool is_broken_request = false;
    };

    std::unordered_map<std::string, ChannelInfo> channels;

    const char* scan_prop = is_team ? DEQ_KEY_TEAM : DEQ_KEY_TARGETNAME;
    for (const auto& ent : entities_) {
        if (ent.classname.empty() || ent.classname == DEQ_CLASS_WORLDSPAWN) {
            continue;
        }
        const auto val = ent.FindProperty(scan_prop);
        if (!val || val->empty()) {
            continue;
        }
        const std::string lower = ToLowerAscii(*val);
        auto& info = channels[lower];
        if (info.canonical_name.empty()) {
            info.canonical_name = std::string(*val);
        }
        info.members.push_back(DescribeEntityBrief(ent.index));
    }

    if (is_receiver) {
        for (const auto& b : graph_.broken_links) {
            if (b.missing_target_name.empty()) {
                continue;
            }
            const std::string lower = ToLowerAscii(b.missing_target_name);
            if (!channels.contains(lower)) {
                auto& info = channels[lower];
                info.canonical_name = b.missing_target_name;
                info.is_broken_request = true;
                info.members.push_back("wanted by " + DescribeEntityBrief(b.source_entity_index));
            }
        }
    }

    std::vector<ChannelInfo> sorted;
    sorted.reserve(channels.size());
    for (auto& [_, info] : channels) {
        sorted.push_back(std::move(info));
    }
    std::sort(sorted.begin(), sorted.end(), [](const ChannelInfo& a, const ChannelInfo& b) {
        if (a.is_broken_request != b.is_broken_request) {
            return a.is_broken_request;
        }
        return NaturalLessIgnoreCase(a.canonical_name, b.canonical_name);
    });

    QSignalBlocker blocker(link_channel_combo_);
    link_channel_combo_->clear();

    for (const auto& ch : sorted) {
        QString summary;
        if (ch.members.size() <= 2) {
            summary = ch.members.join(", ");
        } else {
            summary = QString("%1, %2 (+%3)")
            .arg(ch.members[0], ch.members[1])
                .arg(ch.members.size() - 2);
        }

        const QString pure = QString::fromStdString(ch.canonical_name);
        const QString display = ch.is_broken_request
                                    ? QString("%1  —  [BROKEN] %2").arg(pure, summary)
                                    : QString("%1  —  %2").arg(pure, summary);
        link_channel_combo_->addItem(display, pure);
    }

    QString current_val;
    if (entity) {
        if (const auto v = entity->FindProperty(active_key.toStdString())) {
            current_val = ToQString(*v);
        }
    }
    link_channel_combo_->setEditText(current_val);
}

void EntityInspectorDock::ApplyLinkHelper() {
    if (read_only_ || selected_entity_index_ < 0) {
        return;
    }
    const QString key = link_key_combo_->currentText().trimmed();
    const QString channel = CleanChannelInput(link_channel_combo_->currentText());
    if (key.isEmpty() || channel.isEmpty()) {
        return;
    }
    link_channel_combo_->setEditText(channel);
    emit propertySetRequested(selected_entity_index_, key, channel);
}

void EntityInspectorDock::GenerateUniqueLinkName() {
    std::unordered_set<std::string> used;
    static constexpr std::array<std::string_view, 7> kAllLinkKeys = {
        DEQ_KEY_TARGET, DEQ_KEY_TARGETNAME, DEQ_KEY_DEATHTARGET,
        DEQ_KEY_PATHTARGET, DEQ_KEY_COMBATTARGET, DEQ_KEY_KILLTARGET, DEQ_KEY_TEAM
    };
    for (const auto& ent : entities_) {
        for (const auto key : kAllLinkKeys) {
            if (const auto v = ent.FindProperty(key); v && !v->empty()) {
                used.insert(ToLowerAscii(*v));
            }
        }
    }

    const QString active_key = link_key_combo_->currentText();
    const std::string base = (active_key == DEQ_KEY_TEAM) ? "deq_team_" : "deq_link_";
    int n = 1;
    std::string candidate;
    do {
        candidate = base + std::to_string(n++);
    } while (used.contains(candidate));

    link_channel_combo_->setEditText(QString::fromStdString(candidate));
}

void EntityInspectorDock::PopulatePatchSummaryList() {
    patch_list_->clear();

    std::size_t remap_cnt = 0;
    std::size_t mod_cnt = 0;
    std::size_t add_cnt = 0;
    const std::size_t del_cnt = deleted_entities_.size();

    for (const auto& ent : entities_) {
        const auto st = PatchStatusOf(ent.index);
        if (st == patches::EntityPatchStatus::Modified) {
            ++mod_cnt;
            auto* item = new QListWidgetItem(
                QString("[MOD] %1").arg(DescribeEntityBrief(ent.index)), patch_list_);
            item->setData(kRoleEntityIndex, ent.index);
            item->setData(kRoleIsDeleted, false);
            item->setData(kRoleIsRemapped, false);
            item->setForeground(QBrush(QColor(255, 195, 75)));
        } else if (st == patches::EntityPatchStatus::Added) {
            ++add_cnt;
            auto* item = new QListWidgetItem(
                QString("[ADD] %1").arg(DescribeEntityBrief(ent.index)), patch_list_);
            item->setData(kRoleEntityIndex, ent.index);
            item->setData(kRoleIsDeleted, false);
            item->setData(kRoleIsRemapped, false);
            item->setForeground(QBrush(QColor(80, 230, 130)));
        } else if (st == patches::EntityPatchStatus::Remapped) {
            ++remap_cnt;
            auto* item = new QListWidgetItem(
                QString("[REMAP] %1").arg(DescribeEntityBrief(ent.index)), patch_list_);
            item->setData(kRoleEntityIndex, ent.index);
            item->setData(kRoleIsDeleted, false);
            item->setData(kRoleIsRemapped, true);
            item->setForeground(QBrush(QColor(95, 205, 245)));
        }
    }

    for (const auto& del : deleted_entities_) {
        auto* item = new QListWidgetItem(
            QString("[DEL] #%1 %2")
                .arg(del.index)
                .arg(QString::fromStdString(del.classname)),
            patch_list_);
        item->setData(kRoleEntityIndex, del.index);
        item->setData(kRoleIsDeleted, true);
        item->setData(kRoleIsRemapped, false);
        item->setForeground(QBrush(QColor(235, 100, 100)));
    }

    const std::size_t total = remap_cnt + mod_cnt + add_cnt + del_cnt;
    if (total == 0) {
        patch_summary_label_->setText("No remap or override changes (matches original BSP)");
    } else {
        patch_summary_label_->setText(
            QString("Changes: %1 remapped, %2 modified, %3 added, %4 deleted")
                .arg(remap_cnt)
                .arg(mod_cnt)
                .arg(add_cnt)
                .arg(del_cnt));
    }

    if (patch_tab_index_ >= 0) {
        detail_tabs_->setTabText(
            patch_tab_index_,
            total > 0 ? QString("Patch (%1)").arg(total) : QString("Patch"));
    }
}

void EntityInspectorDock::UpdateEditButtonsState(const bsp::Entity* entity) {
    const bool has_ent = (entity != nullptr);
    const bool can_edit = !read_only_ && has_ent;
    const bool non_world = has_ent && (entity->index > 0);
    const bool is_brush = has_ent && entity->brush_model_index.has_value() && *entity->brush_model_index > 0;
    const auto pstatus = has_ent ? PatchStatusOf(entity->index) : patches::EntityPatchStatus::Unchanged;

    class_combo_->setEnabled(can_edit && non_world);
    add_key_combo_->setEnabled(can_edit);
    add_value_edit_->setEnabled(can_edit);
    set_prop_btn_->setEnabled(can_edit);
    del_prop_btn_->setEnabled(can_edit);

    npc_disposition_combo_->setEnabled(can_edit && non_world && !is_brush);
    npc_immortal_check_->setEnabled(can_edit && non_world && !is_brush);
    actor_skin_combo_->setEnabled(can_edit && non_world && !is_brush);
    actor_weapon_combo_->setEnabled(can_edit && non_world && !is_brush);

    move_here_btn_->setEnabled(can_edit && non_world && !is_brush);
    snap_floor_btn_->setEnabled(can_edit && non_world && !is_brush && entity->origin.has_value());
    duplicate_btn_->setEnabled(can_edit && non_world && !is_brush);
    delete_ent_btn_->setEnabled(can_edit && non_world);
    revert_ent_btn_->setEnabled(
        can_edit && (pstatus == patches::EntityPatchStatus::Modified ||
                     pstatus == patches::EntityPatchStatus::Added));

    link_key_combo_->setEnabled(!entities_.empty());
    link_channel_combo_->setEnabled(!entities_.empty());
    link_new_id_btn_->setEnabled(can_edit);
    link_apply_btn_->setEnabled(can_edit);
    link_clear_btn_->setEnabled(can_edit);

    spawn_class_combo_->setEnabled(!read_only_ && !entities_.empty());
    spawn_here_btn_->setEnabled(!read_only_ && !entities_.empty());
    patch_revert_restore_btn_->setEnabled(!read_only_ && patch_list_->count() > 0);
    patch_jump_btn_->setEnabled(patch_list_->count() > 0);
}

const bsp::Entity* EntityInspectorDock::FindEntityByIndex(int entity_index) const noexcept {
    if (entity_index < 0) {
        return nullptr;
    }
    for (const auto& ent : entities_) {
        if (ent.index == entity_index) {
            return &ent;
        }
    }
    return nullptr;
}

const config::EntityBox* EntityInspectorDock::FindBoxByEntityIndex(int entity_index) const noexcept {
    if (const auto it = boxes_by_entity_.find(entity_index); it != boxes_by_entity_.end()) {
        return &it->second;
    }
    return nullptr;
}

patches::EntityPatchStatus EntityInspectorDock::PatchStatusOf(int entity_index) const noexcept {
    if (const auto it = status_by_index_.find(entity_index); it != status_by_index_.end()) {
        return it->second;
    }
    return patches::EntityPatchStatus::Unchanged;
}

QString EntityInspectorDock::DescribeEntityBrief(int entity_index) const {
    const auto* ent = FindEntityByIndex(entity_index);
    const QString idx_txt = patches::MapOverridePatch::IsAddedEntityIndex(entity_index)
                                ? QString("+%1").arg(entity_index - patches::kAddedEntityIndexBase)
                                : QString("#%1").arg(entity_index);
    if (!ent) {
        return idx_txt;
    }
    return QString("%1 %2").arg(idx_txt, QString::fromStdString(ent->classname));
}

} // namespace dequake::app
