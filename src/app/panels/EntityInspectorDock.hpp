#pragma once

#include "bsp/BspTypes.hpp"
#include "bsp/EntityLogicGraph.hpp"
#include "config/EntityDefRegistry.hpp"
#include "models/PlayerModelCatalog.hpp"
#include "patches/MapOverridePatch.hpp"

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <QCheckBox>
#include <QComboBox>
#include <QDockWidget>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTabWidget>
#include <QTableWidget>

namespace dequake::app {

class EntityInspectorDock final : public QDockWidget {
    Q_OBJECT

public:
    explicit EntityInspectorDock(QWidget* parent = nullptr);

    void SetPlayerModelCatalog(const models::PlayerModelCatalog& catalog);

    void SetSceneState(const patches::AppliedEntitySet& applied,
                       const bsp::EntityLogicGraph& graph,
                       const config::EntityDefRegistry& registry,
                       bool read_only,
                       bool preserve_selection = false);

    void SetEntities(const std::vector<bsp::Entity>& entities,
                     const config::EntityDefRegistry& registry);

    void UpdateEntityBoxes(const std::vector<config::EntityBox>& boxes);
    void Clear();
    void SelectEntity(int entity_index);

signals:
    void entitySelected(int entity_index);
    void focusEntityRequested(int entity_index);

    void propertySetRequested(int entity_index, const QString& key, const QString& value);
    void propertyRemoveRequested(int entity_index, const QString& key);
    void npcDispositionChanged(int entity_index, const QString& disposition);
    void npcImmortalChanged(int entity_index, bool immortal);
    void moveToCameraRequested(int entity_index);
    void snapToFloorRequested(int entity_index);
    void duplicateEntityRequested(int entity_index);
    void deleteEntityRequested(int entity_index);
    void revertEntityRequested(int entity_index);
    void restoreDeletedEntityRequested(int entity_index);
    void addEntityAtCameraRequested(const QString& classname);

private:
    void BuildUi();
    void PopulateClassChoices();
    void RebuildEntityList();
    void PopulateSelectedPanels(const bsp::Entity* entity);
    void PopulatePropertiesTable(const bsp::Entity* entity);
    void PopulateNpcControls(const bsp::Entity* entity);
    void PopulateActorAppearanceControls(const bsp::Entity* entity);
    void PopulateLinksList(const bsp::Entity* entity);
    void PopulateLinkHelper(const bsp::Entity* entity);
    void PopulatePatchSummaryList();
    void UpdateEditButtonsState(const bsp::Entity* entity);

    void ApplyLinkHelper();
    void GenerateUniqueLinkName();
    QString BuildChannelTooltip(std::string_view prop_key, std::string_view channel_name) const;

    const bsp::Entity* FindEntityByIndex(int entity_index) const noexcept;
    const config::EntityBox* FindBoxByEntityIndex(int entity_index) const noexcept;
    patches::EntityPatchStatus PatchStatusOf(int entity_index) const noexcept;
    QString DescribeEntityBrief(int entity_index) const;

    std::vector<bsp::Entity> entities_;
    std::vector<bsp::Entity> deleted_entities_;
    std::unordered_map<int, patches::EntityPatchStatus> status_by_index_;
    std::unordered_map<int, config::EntityBox> boxes_by_entity_;
    bsp::EntityLogicGraph graph_;
    config::EntityDefRegistry registry_;
    models::PlayerModelCatalog player_catalog_;
    bool read_only_ = false;
    int selected_entity_index_ = -1;

    // Верхняя часть: список всех активных сущностей
    QLabel* readonly_banner_ = nullptr;
    QLineEdit* filter_edit_ = nullptr;
    QLabel* count_label_ = nullptr;
    QListWidget* entity_list_ = nullptr;

    // Заголовок выбранной сущности
    QLabel* selected_header_label_ = nullptr;
    QLabel* model_status_label_ = nullptr;
    QPushButton* focus_button_ = nullptr;

    // Вкладки нижней части
    QTabWidget* detail_tabs_ = nullptr;
    int links_tab_index_ = -1;
    int patch_tab_index_ = -1;

    // Вкладка 1: Properties + выбор класса + NPC + внешний вид актёра (Skin / Wep)
    QTableWidget* properties_table_ = nullptr;
    QComboBox* class_combo_ = nullptr;
    QComboBox* npc_disposition_combo_ = nullptr;
    QCheckBox* npc_immortal_check_ = nullptr;
    QWidget* actor_appearance_widget_ = nullptr;
    QComboBox* actor_skin_combo_ = nullptr;
    QComboBox* actor_weapon_combo_ = nullptr;
    QComboBox* add_key_combo_ = nullptr;
    QLineEdit* add_value_edit_ = nullptr;
    QPushButton* set_prop_btn_ = nullptr;
    QPushButton* del_prop_btn_ = nullptr;
    QPushButton* move_here_btn_ = nullptr;
    QPushButton* snap_floor_btn_ = nullptr;
    QPushButton* duplicate_btn_ = nullptr;
    QPushButton* delete_ent_btn_ = nullptr;
    QPushButton* revert_ent_btn_ = nullptr;

    // Вкладка 2: Logic Links + Link Helper
    QLabel* links_summary_label_ = nullptr;
    QListWidget* links_list_ = nullptr;
    QComboBox* link_key_combo_ = nullptr;
    QLabel* link_role_hint_label_ = nullptr;
    QComboBox* link_channel_combo_ = nullptr;
    QPushButton* link_new_id_btn_ = nullptr;
    QPushButton* link_apply_btn_ = nullptr;
    QPushButton* link_clear_btn_ = nullptr;

    // Вкладка 3: Patch Changes + добавление новых сущностей
    QComboBox* spawn_class_combo_ = nullptr;
    QPushButton* spawn_here_btn_ = nullptr;
    QLabel* patch_summary_label_ = nullptr;
    QListWidget* patch_list_ = nullptr;
    QPushButton* patch_jump_btn_ = nullptr;
    QPushButton* patch_revert_restore_btn_ = nullptr;
};

} // namespace dequake::app
