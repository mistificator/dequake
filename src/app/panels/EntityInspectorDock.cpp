#include "EntityInspectorDock.hpp"
#include "patches/PatchKeys.h"
#include "util/ParseUtil.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <set>
#include <unordered_set>

#include <QAbstractItemView>
#include <QBrush>
#include <QColor>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QPixmap>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

namespace dequake::app {

namespace {

constexpr int kRoleEntityIndex = Qt::UserRole;
constexpr int kRoleIsDeleted = Qt::UserRole + 1;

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

std::string ExtractActorModelDir(const bsp::Entity& ent, const models::PlayerModelCatalog& catalog) {
    if (const auto pskin = ent.FindProperty(DEQ_KEY_PLAYER_SKIN); pskin && !pskin->empty()) {
        const std::string low = util::ToLowerTrimmed(*pskin);
        if (const std::size_t slash = low.find('/'); slash != std::string::npos && slash > 0) {
            return low.substr(0, slash);
        }
    }
    if (util::EqualsIgnoreCase(ent.classname, DEQ_CLASS_MISC_ACTOR)) {
        return "male";
    }
    const std::string low = util::ToLowerAscii(ent.classname);
    const std::string_view pref(DEQ_CLASS_ACTOR_PREFIX);
    if (low.starts_with(pref) && low.size() > pref.size()) {
        const std::string tail = low.substr(pref.size());
        if (catalog.FindByName(tail) != nullptr) {
            return tail;
        }
    }
    return {};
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
    filter_edit_->setPlaceholderText("Filter classname, target, MOD, ADD, ZONE, BROKEN...");
    filter_edit_->setClearButtonEnabled(true);
    list_layout->addWidget(filter_edit_);

    count_label_ = new QLabel("Entities: 0", list_panel);
    list_layout->addWidget(count_label_);

    entity_list_ = new QListWidget(list_panel);
    entity_list_->setUniformItemSizes(true);
    list_layout->addWidget(entity_list_);

    // --- Нижняя часть: заголовок + вкладки Properties / AI & Zone / Links / Patch ---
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

    auto* model_row = new QHBoxLayout();
    model_row->setContentsMargins(0, 0, 0, 0);
    model_row->setSpacing(4);

    model_status_label_ = new QLabel("", detail_panel);
    model_status_label_->setWordWrap(true);
    model_row->addWidget(model_status_label_, 1);

    open_model_studio_btn_ = new QPushButton("Model Studio", detail_panel);
    open_model_studio_btn_->setEnabled(false);
    open_model_studio_btn_->setToolTip("Open this entity's 3D model in Model Studio");
    model_row->addWidget(open_model_studio_btn_);
    detail_layout->addLayout(model_row);

    detail_tabs_ = new QTabWidget(detail_panel);

    // === Вкладка 1: Properties ===
    auto* props_tab = new QWidget(detail_tabs_);
    auto* props_layout = new QVBoxLayout(props_tab);
    props_layout->setContentsMargins(4, 4, 4, 4);
    props_layout->setSpacing(4);

    auto* class_row = new QHBoxLayout();
    class_row->addWidget(new QLabel("Class:", props_tab));
    class_combo_ = new QComboBox(props_tab);
    class_combo_->setEditable(true);
    class_combo_->setInsertPolicy(QComboBox::NoInsert);
    class_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    class_combo_->setMinimumContentsLength(14);
    class_row->addWidget(class_combo_, 1);
    props_layout->addLayout(class_row);

    auto* npc_row = new QHBoxLayout();
    npc_row->addWidget(new QLabel("NPC:", props_tab));
    npc_disposition_combo_ = new QComboBox(props_tab);
    npc_disposition_combo_->addItem("Default", "");
    npc_disposition_combo_->addItem("Hostile", "hostile");
    npc_disposition_combo_->addItem("Passive", "passive");
    npc_disposition_combo_->addItem("Neutral", "neutral");
    npc_disposition_combo_->addItem("Friendly", "friendly");
    npc_row->addWidget(npc_disposition_combo_, 1);

    npc_immortal_check_ = new QCheckBox("Immortal", props_tab);
    npc_row->addWidget(npc_immortal_check_);
    props_layout->addLayout(npc_row);

    // Внешний вид стандартного актёра players/<model>/ (Skin + VWeap)
    actor_appearance_widget_ = new QWidget(props_tab);
    auto* app_lay = new QVBoxLayout(actor_appearance_widget_);
    app_lay->setContentsMargins(0, 0, 0, 0);
    app_lay->setSpacing(3);

    auto* skin_row = new QHBoxLayout();
    skin_row->addWidget(new QLabel("Skin:", actor_appearance_widget_));
    actor_skin_combo_ = new QComboBox(actor_appearance_widget_);
    actor_skin_combo_->setEditable(true);
    actor_skin_combo_->setInsertPolicy(QComboBox::NoInsert);
    skin_row->addWidget(actor_skin_combo_, 1);
    app_lay->addLayout(skin_row);

    auto* wep_row = new QHBoxLayout();
    wep_row->addWidget(new QLabel("Wep:", actor_appearance_widget_));
    actor_weapon_combo_ = new QComboBox(actor_appearance_widget_);
    actor_weapon_combo_->setEditable(true);
    actor_weapon_combo_->setInsertPolicy(QComboBox::NoInsert);
    wep_row->addWidget(actor_weapon_combo_, 1);
    app_lay->addLayout(wep_row);

    actor_appearance_widget_->setVisible(false);
    props_layout->addWidget(actor_appearance_widget_);

    // Выбор мультискина для запечённой модели (skin = 0..N)
    baked_skin_widget_ = new QWidget(props_tab);
    auto* bs_row = new QHBoxLayout(baked_skin_widget_);
    bs_row->setContentsMargins(0, 0, 0, 0);
    bs_row->addWidget(new QLabel("Baked Skin:", baked_skin_widget_));
    baked_skin_combo_ = new QComboBox(baked_skin_widget_);
    bs_row->addWidget(baked_skin_combo_, 1);
    baked_skin_widget_->setVisible(false);
    props_layout->addWidget(baked_skin_widget_);

    // Блок RPG (NPC ID, Dialogue, Spawn If)
    rpg_widget_ = new QWidget(props_tab);
    auto* rpg_lay = new QVBoxLayout(rpg_widget_);
    rpg_lay->setContentsMargins(0, 2, 0, 2);
    rpg_lay->setSpacing(3);

    auto* npc_id_row = new QHBoxLayout();
    npc_id_row->addWidget(new QLabel("NPC ID:", rpg_widget_));
    rpg_npc_id_edit_ = new QLineEdit(rpg_widget_);
    rpg_npc_id_edit_->setPlaceholderText("e.g. corp_vance");
    rpg_npc_id_apply_btn_ = new QPushButton("Set", rpg_widget_);
    rpg_npc_id_apply_btn_->setFixedWidth(38);
    npc_id_row->addWidget(rpg_npc_id_edit_, 1);
    npc_id_row->addWidget(rpg_npc_id_apply_btn_);
    rpg_lay->addLayout(npc_id_row);

    auto* dlg_row = new QHBoxLayout();
    dlg_row->addWidget(new QLabel("Dialogue:", rpg_widget_));
    rpg_dialogue_combo_ = new QComboBox(rpg_widget_);
    rpg_dialogue_combo_->setEditable(true);
    rpg_dialogue_combo_->setInsertPolicy(QComboBox::NoInsert);
    rpg_dialogue_edit_btn_ = new QPushButton("Edit", rpg_widget_);
    rpg_dialogue_edit_btn_->setFixedWidth(40);
    rpg_dialogue_new_btn_ = new QPushButton("+New", rpg_widget_);
    rpg_dialogue_new_btn_->setFixedWidth(46);
    dlg_row->addWidget(rpg_dialogue_combo_, 1);
    dlg_row->addWidget(rpg_dialogue_edit_btn_);
    dlg_row->addWidget(rpg_dialogue_new_btn_);
    rpg_lay->addLayout(dlg_row);

    auto* sp_row = new QHBoxLayout();
    sp_row->addWidget(new QLabel("Spawn If:", rpg_widget_));
    rpg_spawn_if_edit_ = new QLineEdit(rpg_widget_);
    rpg_spawn_if_edit_->setPlaceholderText("e.g. flag:door_open && !in_squad:vance");
    rpg_spawn_if_apply_btn_ = new QPushButton("Set", rpg_widget_);
    rpg_spawn_if_apply_btn_->setFixedWidth(38);
    sp_row->addWidget(rpg_spawn_if_edit_, 1);
    sp_row->addWidget(rpg_spawn_if_apply_btn_);
    rpg_lay->addLayout(sp_row);

    rpg_widget_->setVisible(false);
    props_layout->addWidget(rpg_widget_);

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

    auto* prop_edit_row = new QHBoxLayout();
    add_key_combo_ = new QComboBox(props_tab);
    add_key_combo_->setEditable(true);
    add_key_combo_->setMinimumWidth(96);
    add_key_combo_->addItems({
        DEQ_KEY_CLASSNAME, DEQ_KEY_ORIGIN, DEQ_KEY_ANGLE, DEQ_KEY_ANGLES,
        DEQ_KEY_TARGET, DEQ_KEY_TARGETNAME, DEQ_KEY_DEATHTARGET, DEQ_KEY_PATHTARGET,
        DEQ_KEY_COMBATTARGET, DEQ_KEY_KILLTARGET, DEQ_KEY_TEAM,
        "spawnflags", DEQ_KEY_MODEL, DEQ_KEY_SKIN, DEQ_KEY_NOISE, "message", "delay", "wait",
        DEQ_KEY_DISPOSITION, DEQ_KEY_IMMORTAL, DEQ_KEY_PLAYER_SKIN, DEQ_KEY_MODEL2,
        DEQ_KEY_NPC_ID, DEQ_KEY_DIALOGUE, DEQ_KEY_SPAWN_IF, DEQ_KEY_AI_FLAGS,
        DEQ_KEY_ZONE_RADIUS, DEQ_KEY_BANTER_NPC, DEQ_KEY_BANTER_TEXT,
        DEQ_KEY_BANTER_SOUND, DEQ_KEY_ZONE_SET_NODE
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
    prop_edit_row->addWidget(del_prop_btn_);
    props_layout->addLayout(prop_edit_row);

    auto* ent_actions_row = new QHBoxLayout();
    move_here_btn_ = new QPushButton("Move", props_tab);
    move_here_btn_->setToolTip("Move entity origin & angle to current camera pose");
    snap_floor_btn_ = new QPushButton("Floor", props_tab);
    snap_floor_btn_->setToolTip("Snap entity down onto the floor below");
    duplicate_btn_ = new QPushButton("Dup", props_tab);
    duplicate_btn_->setToolTip("Duplicate selected entity at camera pose");
    delete_ent_btn_ = new QPushButton("Del", props_tab);
    delete_ent_btn_->setToolTip("Mark entity deleted in override patch");
    revert_ent_btn_ = new QPushButton("Rev", props_tab);
    revert_ent_btn_->setToolTip("Revert entity changes back to original BSP");

    ent_actions_row->addWidget(move_here_btn_);
    ent_actions_row->addWidget(snap_floor_btn_);
    ent_actions_row->addWidget(duplicate_btn_);
    ent_actions_row->addWidget(delete_ent_btn_);
    ent_actions_row->addWidget(revert_ent_btn_);
    props_layout->addLayout(ent_actions_row);

    detail_tabs_->addTab(props_tab, "Properties");

    // === Вкладка 2: Companion AI & Banter Zone ===
    auto* comp_scroll = new QScrollArea(detail_tabs_);
    comp_scroll->setWidgetResizable(true);
    comp_scroll->setFrameShape(QFrame::NoFrame);
    companion_panel_ = new CompanionInspectorPanel(comp_scroll);
    comp_scroll->setWidget(companion_panel_);
    companion_tab_index_ = detail_tabs_->addTab(comp_scroll, "AI / Zone");

    // === Вкладка 3: Logic Links + Link Helper ===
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

    auto* lh_row1 = new QHBoxLayout();
    link_key_combo_ = new QComboBox(links_tab);
    link_key_combo_->addItems({
        DEQ_KEY_TARGET, DEQ_KEY_TARGETNAME, DEQ_KEY_DEATHTARGET,
        DEQ_KEY_PATHTARGET, DEQ_KEY_COMBATTARGET, DEQ_KEY_KILLTARGET, DEQ_KEY_TEAM
    });
    lh_row1->addWidget(link_key_combo_);

    link_channel_combo_ = new QComboBox(links_tab);
    link_channel_combo_->setEditable(true);
    link_channel_combo_->setInsertPolicy(QComboBox::NoInsert);
    lh_row1->addWidget(link_channel_combo_, 1);

    link_new_id_btn_ = new QPushButton("New ID", links_tab);
    link_new_id_btn_->setFixedWidth(56);
    lh_row1->addWidget(link_new_id_btn_);
    links_layout->addLayout(lh_row1);

    link_role_hint_label_ = new QLabel("", links_tab);
    link_role_hint_label_->setStyleSheet("color: #9aa4b2; font-size: 11px;");
    link_role_hint_label_->setWordWrap(true);
    links_layout->addWidget(link_role_hint_label_);

    auto* lh_row2 = new QHBoxLayout();
    link_apply_btn_ = new QPushButton("Link", links_tab);
    link_clear_btn_ = new QPushButton("Unlink", links_tab);
    lh_row2->addWidget(link_apply_btn_);
    lh_row2->addWidget(link_clear_btn_);
    links_layout->addLayout(lh_row2);

    links_tab_index_ = detail_tabs_->addTab(links_tab, "Links");

    // === Вкладка 4: Patch Changes ===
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
    spawn_here_btn_->setToolTip("Add new entity at current camera position & yaw");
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

    // --- Подключение сигналов ---
    connect(filter_edit_, &QLineEdit::textChanged, this, &EntityInspectorDock::RebuildEntityList);

    connect(entity_list_, &QListWidget::currentItemChanged, this,
            [this](QListWidgetItem* current, QListWidgetItem*) {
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

    connect(open_model_studio_btn_, &QPushButton::clicked, this, &EntityInspectorDock::OnOpenModelInStudio);

    connect(class_combo_, &QComboBox::activated, this, [this](int) {
        if (read_only_ || selected_entity_index_ <= 0) return;
        const QString cls = class_combo_->currentText().trimmed();
        if (!cls.isEmpty()) {
            emit propertySetRequested(selected_entity_index_, DEQ_KEY_CLASSNAME, cls);
        }
    });

    connect(npc_disposition_combo_, &QComboBox::activated, this, [this](int) {
        if (read_only_ || selected_entity_index_ <= 0) return;
        emit npcDispositionChanged(selected_entity_index_, npc_disposition_combo_->currentData().toString());
    });

    connect(npc_immortal_check_, &QCheckBox::toggled, this, [this](bool checked) {
        if (read_only_ || selected_entity_index_ <= 0) return;
        emit npcImmortalChanged(selected_entity_index_, checked);
    });

    connect(actor_skin_combo_, &QComboBox::activated, this, [this](int) {
        if (read_only_ || selected_entity_index_ <= 0) return;
        const QString val = actor_skin_combo_->currentText().trimmed();
        if (val.isEmpty() || val.startsWith("(")) {
            emit propertyRemoveRequested(selected_entity_index_, DEQ_KEY_PLAYER_SKIN);
        } else {
            emit propertySetRequested(selected_entity_index_, DEQ_KEY_PLAYER_SKIN, val);
        }
    });

    connect(actor_weapon_combo_, &QComboBox::activated, this, [this](int) {
        if (read_only_ || selected_entity_index_ <= 0) return;
        const QString data = actor_weapon_combo_->currentData().toString();
        const QString val = data.isEmpty() ? actor_weapon_combo_->currentText().trimmed() : data;
        if (val.isEmpty() || val == "(default)") {
            emit propertyRemoveRequested(selected_entity_index_, DEQ_KEY_MODEL2);
        } else {
            emit propertySetRequested(selected_entity_index_, DEQ_KEY_MODEL2, val);
        }
    });

    connect(baked_skin_combo_, &QComboBox::activated, this, [this](int idx) {
        if (read_only_ || selected_entity_index_ <= 0 || idx < 0) return;
        if (idx == 0) {
            emit propertyRemoveRequested(selected_entity_index_, DEQ_KEY_SKIN);
        } else {
            emit propertySetRequested(selected_entity_index_, DEQ_KEY_SKIN, QString::number(idx));
        }
    });

    connect(rpg_npc_id_apply_btn_, &QPushButton::clicked, this, [this]() {
        ApplyRpgTextField(DEQ_KEY_NPC_ID, rpg_npc_id_edit_->text());
    });
    connect(rpg_npc_id_edit_, &QLineEdit::returnPressed, this, [this]() {
        ApplyRpgTextField(DEQ_KEY_NPC_ID, rpg_npc_id_edit_->text());
    });

    connect(rpg_dialogue_combo_, &QComboBox::activated, this, [this](int) {
        ApplyRpgTextField(DEQ_KEY_DIALOGUE, rpg_dialogue_combo_->currentText());
    });
    connect(rpg_dialogue_edit_btn_, &QPushButton::clicked, this, [this]() {
        const QString id = rpg_dialogue_combo_->currentText().trimmed();
        if (!id.isEmpty()) emit editDialogueRequested(id);
    });
    connect(rpg_dialogue_new_btn_, &QPushButton::clicked, this, [this]() {
        if (read_only_ || selected_entity_index_ <= 0) return;
        QString suggested = rpg_npc_id_edit_->text().trimmed();
        if (suggested.isEmpty()) suggested = QString("npc_%1").arg(selected_entity_index_);
        emit createDialogueTemplateRequested(selected_entity_index_, suggested);
    });

    connect(rpg_spawn_if_apply_btn_, &QPushButton::clicked, this, [this]() {
        ApplyRpgTextField(DEQ_KEY_SPAWN_IF, rpg_spawn_if_edit_->text());
    });
    connect(rpg_spawn_if_edit_, &QLineEdit::returnPressed, this, [this]() {
        ApplyRpgTextField(DEQ_KEY_SPAWN_IF, rpg_spawn_if_edit_->text());
    });

    connect(companion_panel_, &CompanionInspectorPanel::propertySetRequested,
            this, &EntityInspectorDock::propertySetRequested);
    connect(companion_panel_, &CompanionInspectorPanel::propertyRemoveRequested,
            this, &EntityInspectorDock::propertyRemoveRequested);

    connect(properties_table_, &QTableWidget::currentCellChanged, this,
            [this](int row, int, int, int) {
                if (row < 0) return;
                const auto* k_item = properties_table_->item(row, 0);
                const auto* v_item = properties_table_->item(row, 1);
                if (k_item && v_item) {
                    add_key_combo_->setCurrentText(k_item->text());
                    add_value_edit_->setText(v_item->text());
                }
            });

    connect(properties_table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (read_only_ || !item || item->column() != 1 || selected_entity_index_ < 0) return;
        const auto* key_item = properties_table_->item(item->row(), 0);
        if (!key_item) return;
        const int ent_idx = selected_entity_index_;
        const QString key = key_item->text();
        const QString val = item->text();
        QTimer::singleShot(0, this, [this, ent_idx, key, val]() {
            emit propertySetRequested(ent_idx, key, val);
        });
    });

    auto apply_quick_prop = [this]() {
        if (read_only_ || selected_entity_index_ < 0) return;
        const QString key = add_key_combo_->currentText().trimmed();
        if (!key.isEmpty()) {
            emit propertySetRequested(selected_entity_index_, key, add_value_edit_->text());
        }
    };
    connect(set_prop_btn_, &QPushButton::clicked, this, apply_quick_prop);
    connect(add_value_edit_, &QLineEdit::returnPressed, this, apply_quick_prop);

    connect(del_prop_btn_, &QPushButton::clicked, this, [this]() {
        if (read_only_ || selected_entity_index_ < 0) return;
        QString key;
        const int row = properties_table_->currentRow();
        if (row >= 0 && properties_table_->item(row, 0)) {
            key = properties_table_->item(row, 0)->text();
        } else {
            key = add_key_combo_->currentText().trimmed();
        }
        if (!key.isEmpty()) {
            emit propertyRemoveRequested(selected_entity_index_, key);
        }
    });

    connect(move_here_btn_, &QPushButton::clicked, this, [this]() {
        if (!read_only_ && selected_entity_index_ > 0) emit moveToCameraRequested(selected_entity_index_);
    });
    connect(snap_floor_btn_, &QPushButton::clicked, this, [this]() {
        if (!read_only_ && selected_entity_index_ > 0) emit snapToFloorRequested(selected_entity_index_);
    });
    connect(duplicate_btn_, &QPushButton::clicked, this, [this]() {
        if (!read_only_ && selected_entity_index_ > 0) emit duplicateEntityRequested(selected_entity_index_);
    });
    connect(delete_ent_btn_, &QPushButton::clicked, this, [this]() {
        if (!read_only_ && selected_entity_index_ > 0) emit deleteEntityRequested(selected_entity_index_);
    });
    connect(revert_ent_btn_, &QPushButton::clicked, this, [this]() {
        if (!read_only_ && selected_entity_index_ >= 0) emit revertEntityRequested(selected_entity_index_);
    });

    connect(links_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        const int target_idx = item->data(kRoleEntityIndex).toInt();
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
        if (read_only_ || selected_entity_index_ <= 0) return;
        const QString key = link_key_combo_->currentText().trimmed();
        if (!key.isEmpty()) {
            emit propertyRemoveRequested(selected_entity_index_, key);
        }
    });

    connect(spawn_here_btn_, &QPushButton::clicked, this, [this]() {
        if (read_only_) return;
        const QString cls = spawn_class_combo_->currentText().trimmed();
        if (!cls.isEmpty()) emit addEntityAtCameraRequested(cls);
    });

    auto jump_patch_item = [this](QListWidgetItem* item) {
        if (!item || item->data(kRoleIsDeleted).toBool()) return;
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
        if (read_only_) return;
        const auto* item = patch_list_->currentItem();
        if (!item) return;
        const int idx = item->data(kRoleEntityIndex).toInt();
        if (item->data(kRoleIsDeleted).toBool()) emit restoreDeletedEntityRequested(idx);
        else                                     emit revertEntityRequested(idx);
    });

    UpdateEditButtonsState(nullptr);
}

void EntityInspectorDock::SetPlayerModelCatalog(const models::PlayerModelCatalog& catalog) {
    player_catalog_ = catalog;
    PopulateClassChoices();
    PopulateActorAppearanceControls(FindEntityByIndex(selected_entity_index_));
}

void EntityInspectorDock::SetBakedActorSkins(
    std::unordered_map<std::string, std::vector<std::string>> skins_by_key) {
    baked_actor_skins_ = std::move(skins_by_key);
    PopulateActorAppearanceControls(FindEntityByIndex(selected_entity_index_));
}

void EntityInspectorDock::SetAvailableDialogues(std::vector<std::string> dialogue_ids) {
    available_dialogues_ = std::move(dialogue_ids);
    PopulateDialogueChoices();
}

void EntityInspectorDock::PopulateClassChoices() {
    std::set<std::string> classes;
    for (const auto& c : registry_.KnownClassnames()) {
        if (!c.empty() && !util::EqualsIgnoreCase(c, DEQ_CLASS_WORLDSPAWN)) {
            classes.insert(c);
        }
    }
    for (const auto& m : player_catalog_.Models()) {
        classes.insert(std::string(DEQ_CLASS_ACTOR_PREFIX) + m.name);
    }
    for (const auto& ent : entities_) {
        if (!ent.classname.empty() && !util::EqualsIgnoreCase(ent.classname, DEQ_CLASS_WORLDSPAWN)) {
            classes.insert(ent.classname);
        }
    }
    classes.insert("info_notnull");

    auto fill = [&](QComboBox* cb) {
        if (!cb) return;
        const QString cur = cb->currentText();
        QSignalBlocker b(cb);
        cb->clear();
        for (const auto& c : classes) {
            cb->addItem(QString::fromStdString(c));
        }
        if (!cur.isEmpty()) cb->setCurrentText(cur);
    };

    fill(class_combo_);
    fill(spawn_class_combo_);
}

void EntityInspectorDock::PopulateDialogueChoices() {
    if (!rpg_dialogue_combo_) return;
    const QString cur = rpg_dialogue_combo_->currentText();
    QSignalBlocker b(rpg_dialogue_combo_);
    rpg_dialogue_combo_->clear();
    rpg_dialogue_combo_->addItem("");
    for (const auto& id : available_dialogues_) {
        rpg_dialogue_combo_->addItem(QString::fromStdString(id));
    }
    rpg_dialogue_combo_->setCurrentText(cur);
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

    if (!preserve_selection || FindEntityByIndex(selected_entity_index_) == nullptr) {
        selected_entity_index_ = -1;
    }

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
        if (ent.FindProperty(DEQ_KEY_ZONE_RADIUS).has_value()) {
            label += "  [ZONE]";
        }

        const auto pstatus = PatchStatusOf(ent.index);
        if (pstatus == patches::EntityPatchStatus::Modified)      label += "  [MOD]";
        else if (pstatus == patches::EntityPatchStatus::Added)    label += "  [ADD]";
        else if (pstatus == patches::EntityPatchStatus::Remapped) label += "  [REMAP]";

        const bool has_broken = graph_.broken_by_entity.contains(ent.index);
        if (has_broken) label += "  [BROKEN]";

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
            if (!matched) continue;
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
            item->setForeground(QBrush(QColor(95, 220, 245)));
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
    PopulateRpgControls(entity);
    PopulateCompanionControls(entity);
    PopulateLinksList(entity);
    PopulateLinkHelper(entity);
    UpdateEditButtonsState(entity);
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
    if (pstatus == patches::EntityPatchStatus::Modified)      badge = " <span style='color:#ffc34b;'>[MODIFIED]</span>";
    else if (pstatus == patches::EntityPatchStatus::Added)    badge = " <span style='color:#50e682;'>[ADDED]</span>";
    else if (pstatus == patches::EntityPatchStatus::Remapped) badge = " <span style='color:#5fdcf5;'>[REMAPPED]</span>";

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

    focus_button_->setEnabled(entity->origin.has_value() || is_brush);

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

        properties_table_->setItem(row, 0, key_item);
        properties_table_->setItem(row, 1, val_item);
    }
}

void EntityInspectorDock::PopulateNpcControls(const bsp::Entity* entity) {
    QSignalBlocker b_cls(class_combo_);
    QSignalBlocker b_disp(npc_disposition_combo_);
    QSignalBlocker b_imm(npc_immortal_check_);

    if (!entity || entity->index <= 0) {
        class_combo_->setCurrentText("");
        npc_disposition_combo_->setCurrentIndex(0);
        npc_immortal_check_->setChecked(false);
        return;
    }

    class_combo_->setCurrentText(QString::fromStdString(entity->classname));

    const std::string disp = util::ToLowerTrimmed(entity->FindProperty(DEQ_KEY_DISPOSITION).value_or(""));
    const int d_idx = npc_disposition_combo_->findData(QString::fromStdString(disp));
    npc_disposition_combo_->setCurrentIndex(d_idx >= 0 ? d_idx : 0);

    const bool imm = entity->FindProperty(DEQ_KEY_IMMORTAL)
                         ? util::IsTrueFlag(*entity->FindProperty(DEQ_KEY_IMMORTAL))
                         : false;
    npc_immortal_check_->setChecked(imm);
}

void EntityInspectorDock::PopulateActorAppearanceControls(const bsp::Entity* entity) {
    QSignalBlocker b_skin(actor_skin_combo_);
    QSignalBlocker b_wep(actor_weapon_combo_);
    QSignalBlocker b_baked(baked_skin_combo_);

    actor_appearance_widget_->setVisible(false);
    baked_skin_widget_->setVisible(false);

    if (!entity || entity->index <= 0) return;

    // 1. Проверяем, есть ли мультискины у запечённой модели
    const std::string cls_key = util::ToLowerAscii(entity->classname);
    if (const auto it = baked_actor_skins_.find(cls_key); it != baked_actor_skins_.end() && !it->second.empty()) {
        baked_skin_combo_->clear();
        for (std::size_t i = 0; i < it->second.size(); ++i) {
            baked_skin_combo_->addItem(
                QString("#%1  %2").arg(i).arg(QString::fromStdString(it->second[i])));
        }
        const int cur_skin = util::ParseInt(entity->FindProperty(DEQ_KEY_SKIN).value_or("0")).value_or(0);
        baked_skin_combo_->setCurrentIndex(std::clamp(cur_skin, 0, baked_skin_combo_->count() - 1));
        baked_skin_widget_->setVisible(true);
    }

    // 2. Стандартные актёры players/<model>/ из PlayerModelCatalog
    const std::string model_dir = ExtractActorModelDir(*entity, player_catalog_);
    const auto* info = model_dir.empty() ? nullptr : player_catalog_.FindByName(model_dir);
    if (!info) return;

    actor_skin_combo_->clear();
    actor_skin_combo_->addItem("(default)");
    for (const auto& s : info->skins) {
        actor_skin_combo_->addItem(QString::fromStdString(s));
    }
    const std::string_view cur_pskin = entity->FindProperty(DEQ_KEY_PLAYER_SKIN).value_or("");
    actor_skin_combo_->setCurrentText(cur_pskin.empty() ? QString("(default)") : ToQString(cur_pskin));

    actor_weapon_combo_->clear();
    actor_weapon_combo_->addItem("(default)", "");
    actor_weapon_combo_->addItem("None (unarmed)", "none");
    for (const auto& w : info->weapons) {
        actor_weapon_combo_->addItem(ToQString(util::FileName(w)), QString::fromStdString(w));
    }
    const std::string_view cur_m2 = entity->FindProperty(DEQ_KEY_MODEL2).value_or("");
    if (cur_m2.empty()) {
        actor_weapon_combo_->setCurrentIndex(0);
    } else if (util::IsNoneSentinel(cur_m2)) {
        actor_weapon_combo_->setCurrentIndex(1);
    } else {
        const QString qm2 = ToQString(cur_m2);
        const int widx = actor_weapon_combo_->findData(qm2);
        if (widx >= 0) actor_weapon_combo_->setCurrentIndex(widx);
        else           actor_weapon_combo_->setCurrentText(qm2);
    }

    actor_appearance_widget_->setVisible(true);
}

void EntityInspectorDock::PopulateRpgControls(const bsp::Entity* entity) {
    QSignalBlocker b_id(rpg_npc_id_edit_);
    QSignalBlocker b_dlg(rpg_dialogue_combo_);
    QSignalBlocker b_sp(rpg_spawn_if_edit_);

    if (!entity || entity->index <= 0) {
        rpg_widget_->setVisible(false);
        return;
    }

    rpg_widget_->setVisible(true);
    rpg_npc_id_edit_->setText(ToQString(entity->FindProperty(DEQ_KEY_NPC_ID).value_or("")));
    rpg_dialogue_combo_->setCurrentText(ToQString(entity->FindProperty(DEQ_KEY_DIALOGUE).value_or("")));
    rpg_spawn_if_edit_->setText(ToQString(entity->FindProperty(DEQ_KEY_SPAWN_IF).value_or("")));
}

void EntityInspectorDock::PopulateCompanionControls(const bsp::Entity* entity) {
    companion_panel_->SetEntity(entity, read_only_);

    if (companion_tab_index_ >= 0) {
        const bool has_ai_or_zone = entity &&
                                    (entity->FindProperty(DEQ_KEY_AI_FLAGS).has_value() ||
                                     entity->FindProperty(DEQ_KEY_ZONE_RADIUS).has_value());
        detail_tabs_->setTabText(companion_tab_index_, has_ai_or_zone ? "AI / Zone *" : "AI / Zone");
    }
}

std::string EntityInspectorDock::ResolveSelectedModelPath(const bsp::Entity* entity) const {
    if (!entity || entity->index <= 0) {
        return {};
    }
    const bool is_brush = entity->brush_model_index.has_value() && *entity->brush_model_index > 0;
    if (is_brush) {
        return {};
    }
    if (const auto* box = FindBoxByEntityIndex(entity->index)) {
        if (!box->is_brush && !box->model_path.empty() && !box->model_path.starts_with('*')) {
            return util::NormalizeVirtualPath(box->model_path);
        }
    }
    if (const auto prop_model = entity->FindProperty(DEQ_KEY_MODEL);
        prop_model && !prop_model->empty() && !prop_model->starts_with('*')) {
        return util::NormalizeVirtualPath(*prop_model);
    }
    const auto def = registry_.Resolve(entity->classname, false);
    if (!def.model_path.empty() && !def.model_path.starts_with('*')) {
        return util::NormalizeVirtualPath(def.model_path);
    }
    return {};
}

void EntityInspectorDock::OnOpenModelInStudio() {
    const bsp::Entity* entity = FindEntityByIndex(selected_entity_index_);
    const std::string model_path = ResolveSelectedModelPath(entity);
    if (!entity || model_path.empty()) {
        return;
    }

    const config::EntityBox* box = FindBoxByEntityIndex(entity->index);

    std::string player_skin;
    if (const auto p = entity->FindProperty(DEQ_KEY_PLAYER_SKIN); p && !p->empty()) {
        player_skin = util::NormalizeVirtualPath(*p);
    } else if (box && !box->player_skin.empty()) {
        player_skin = util::NormalizeVirtualPath(box->player_skin);
    }

    int skin_index = box ? box->skin_index : 0;
    if (const auto s = entity->FindProperty(DEQ_KEY_SKIN)) {
        if (const auto parsed = util::ParseInt(*s); parsed && *parsed >= 0) {
            skin_index = *parsed;
        }
    }

    std::string weapon_path;
    const auto prop_wep = entity->FindProperty(DEQ_KEY_MODEL2)
                              ? entity->FindProperty(DEQ_KEY_MODEL2)
                              : entity->FindProperty(DEQ_KEY_WEAPON_MODEL);
    if (prop_wep && !prop_wep->empty()) {
        weapon_path = util::IsNoneSentinel(*prop_wep)
        ? std::string("none")
        : util::NormalizeVirtualPath(*prop_wep);
    } else if (box && !box->weapon_model_path.empty()) {
        weapon_path = util::NormalizeVirtualPath(box->weapon_model_path);
    }

    emit openModelInStudioRequested(
        QString::fromStdString(model_path),
        QString::fromStdString(player_skin),
        skin_index,
        QString::fromStdString(weapon_path));
}

void EntityInspectorDock::ApplyRpgTextField(const char* key, const QString& raw_text) {
    if (read_only_ || selected_entity_index_ <= 0 || !key) return;
    const QString trimmed = raw_text.trimmed();
    if (trimmed.isEmpty()) {
        emit propertyRemoveRequested(selected_entity_index_, key);
    } else {
        emit propertySetRequested(selected_entity_index_, key, trimmed);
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
            QString("Map graph: %1 links, %2 broken, %3 banter zones")
                .arg(graph_.links.size())
                .arg(graph_.broken_links.size())
                .arg(graph_.banter_zones.size()));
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
            broken_count > 0 ? QString("Links (%1!)").arg(total) : QString("Links (%1)").arg(total));
    }
}

QString EntityInspectorDock::BuildChannelTooltip(
    std::string_view prop_key,
    std::string_view channel_name) const {
    const bool is_team = util::EqualsIgnoreCase(prop_key, DEQ_KEY_TEAM);
    const char* lookup_key = is_team ? DEQ_KEY_TEAM : DEQ_KEY_TARGETNAME;
    QStringList members;
    for (const auto& e : entities_) {
        if (const auto v = e.FindProperty(lookup_key); v && util::EqualsIgnoreCase(util::TrimAscii(*v), channel_name)) {
            members.push_back(DescribeEntityBrief(e.index));
            if (members.size() >= 6) break;
        }
    }
    return members.isEmpty() ? QString("No matching entities yet") : members.join(", ");
}

void EntityInspectorDock::PopulateLinkHelper(const bsp::Entity* entity) {
    QSignalBlocker b(link_channel_combo_);
    link_channel_combo_->clear();

    const std::string key = link_key_combo_->currentText().toStdString();
    const bool is_team = util::EqualsIgnoreCase(key, DEQ_KEY_TEAM);
    const char* scan_key = is_team ? DEQ_KEY_TEAM : DEQ_KEY_TARGETNAME;

    std::set<std::string> channels;
    for (const auto& e : entities_) {
        if (const auto v = e.FindProperty(scan_key)) {
            const std::string_view t = util::TrimAscii(*v);
            if (!t.empty()) channels.insert(std::string(t));
        }
    }

    for (const auto& ch : channels) {
        link_channel_combo_->addItem(QString::fromStdString(ch));
        link_channel_combo_->setItemData(
            link_channel_combo_->count() - 1,
            BuildChannelTooltip(key, ch),
            Qt::ToolTipRole);
    }

    if (entity) {
        const std::string_view cur = entity->FindProperty(key).value_or("");
        link_channel_combo_->setCurrentText(ToQString(cur));
    }

    if (util::EqualsIgnoreCase(key, DEQ_KEY_TARGETNAME)) {
        link_role_hint_label_->setText("Receiver ID: other triggers/dialogues can fire this entity.");
    } else if (is_team) {
        link_role_hint_label_->setText("Group ID: doors/plats with the same team move together.");
    } else {
        link_role_hint_label_->setText("Sender link: fires all entities whose targetname matches.");
    }
}

void EntityInspectorDock::ApplyLinkHelper() {
    if (read_only_ || selected_entity_index_ <= 0) return;
    const QString key = link_key_combo_->currentText().trimmed();
    const QString ch = link_channel_combo_->currentText().trimmed();
    if (key.isEmpty()) return;
    if (ch.isEmpty()) emit propertyRemoveRequested(selected_entity_index_, key);
    else              emit propertySetRequested(selected_entity_index_, key, ch);
}

void EntityInspectorDock::GenerateUniqueLinkName() {
    std::unordered_set<std::string> used;
    for (const auto& e : entities_) {
        for (const char* k : { DEQ_KEY_TARGETNAME, DEQ_KEY_TARGET, DEQ_KEY_TEAM }) {
            if (const auto v = e.FindProperty(k)) {
                used.insert(util::ToLowerTrimmed(*v));
            }
        }
    }
    for (int n = 1; n < 9999; ++n) {
        const std::string cand = "dq_link_" + std::to_string(n);
        if (!used.contains(cand)) {
            link_channel_combo_->setCurrentText(QString::fromStdString(cand));
            return;
        }
    }
}

void EntityInspectorDock::PopulatePatchSummaryList() {
    patch_list_->clear();

    std::size_t mod_cnt = 0;
    std::size_t add_cnt = 0;
    const std::size_t del_cnt = deleted_entities_.size();

    for (const auto& ent : entities_) {
        const auto st = PatchStatusOf(ent.index);
        if (st == patches::EntityPatchStatus::Modified) {
            ++mod_cnt;
            auto* item = new QListWidgetItem(QString("[MOD] %1").arg(DescribeEntityBrief(ent.index)), patch_list_);
            item->setData(kRoleEntityIndex, ent.index);
            item->setData(kRoleIsDeleted, false);
            item->setForeground(QBrush(QColor(255, 195, 75)));
        } else if (st == patches::EntityPatchStatus::Added) {
            ++add_cnt;
            auto* item = new QListWidgetItem(QString("[ADD] %1").arg(DescribeEntityBrief(ent.index)), patch_list_);
            item->setData(kRoleEntityIndex, ent.index);
            item->setData(kRoleIsDeleted, false);
            item->setForeground(QBrush(QColor(80, 230, 130)));
        }
    }

    for (const auto& del : deleted_entities_) {
        auto* item = new QListWidgetItem(
            QString("[DEL] #%1 %2").arg(del.index).arg(QString::fromStdString(del.classname)),
            patch_list_);
        item->setData(kRoleEntityIndex, del.index);
        item->setData(kRoleIsDeleted, true);
        item->setForeground(QBrush(QColor(235, 100, 100)));
    }

    const std::size_t total = mod_cnt + add_cnt + del_cnt;
    if (total == 0) {
        patch_summary_label_->setText("No override changes (map matches original BSP)");
    } else {
        patch_summary_label_->setText(
            QString("Changes: %1 modified, %2 added, %3 deleted").arg(mod_cnt).arg(add_cnt).arg(del_cnt));
    }

    if (patch_tab_index_ >= 0) {
        detail_tabs_->setTabText(patch_tab_index_, total > 0 ? QString("Patch (%1)").arg(total) : QString("Patch"));
    }
}

void EntityInspectorDock::UpdateEditButtonsState(const bsp::Entity* entity) {
    const bool has_ent = (entity != nullptr);
    const bool can_edit = !read_only_ && has_ent;
    const bool non_world = has_ent && (entity->index > 0);
    const bool is_brush = has_ent && entity->brush_model_index.has_value() && *entity->brush_model_index > 0;
    const auto pstatus = has_ent ? PatchStatusOf(entity->index) : patches::EntityPatchStatus::Unchanged;

    const std::string model_path = ResolveSelectedModelPath(entity);
    if (open_model_studio_btn_) {
        open_model_studio_btn_->setEnabled(!model_path.empty());
        open_model_studio_btn_->setToolTip(
            model_path.empty()
                ? QString("Selected entity has no 3D model")
                : QString("Open '%1' in Model Studio").arg(QString::fromStdString(model_path)));
    }

    class_combo_->setEnabled(can_edit && non_world && !is_brush);
    npc_disposition_combo_->setEnabled(can_edit && non_world);
    npc_immortal_check_->setEnabled(can_edit && non_world);
    actor_appearance_widget_->setEnabled(can_edit && non_world);
    baked_skin_widget_->setEnabled(can_edit && non_world);
    rpg_widget_->setEnabled(can_edit && non_world);
    rpg_dialogue_edit_btn_->setEnabled(has_ent && !rpg_dialogue_combo_->currentText().trimmed().isEmpty());

    add_key_combo_->setEnabled(can_edit);
    add_value_edit_->setEnabled(can_edit);
    set_prop_btn_->setEnabled(can_edit);
    del_prop_btn_->setEnabled(can_edit);

    move_here_btn_->setEnabled(can_edit && non_world && !is_brush);
    snap_floor_btn_->setEnabled(can_edit && non_world && !is_brush);
    duplicate_btn_->setEnabled(can_edit && non_world && !is_brush);
    delete_ent_btn_->setEnabled(can_edit && non_world);
    revert_ent_btn_->setEnabled(
        can_edit && (pstatus == patches::EntityPatchStatus::Modified ||
                     pstatus == patches::EntityPatchStatus::Added));

    link_key_combo_->setEnabled(can_edit && non_world);
    link_channel_combo_->setEnabled(can_edit && non_world);
    link_new_id_btn_->setEnabled(can_edit && non_world);
    link_apply_btn_->setEnabled(can_edit && non_world);
    link_clear_btn_->setEnabled(can_edit && non_world);

    spawn_class_combo_->setEnabled(!read_only_ && !entities_.empty());
    spawn_here_btn_->setEnabled(!read_only_ && !entities_.empty());
    patch_revert_restore_btn_->setEnabled(!read_only_ && patch_list_->count() > 0);
    patch_jump_btn_->setEnabled(patch_list_->count() > 0);
}

const bsp::Entity* EntityInspectorDock::FindEntityByIndex(int entity_index) const noexcept {
    if (entity_index < 0) return nullptr;
    for (const auto& ent : entities_) {
        if (ent.index == entity_index) return &ent;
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
    if (!ent) return idx_txt;
    return QString("%1 %2").arg(idx_txt, QString::fromStdString(ent->classname));
}

} // namespace dequake::app
