#pragma once

#include "bsp/BspTypes.hpp"

#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QGroupBox>
#include <QLineEdit>
#include <QPushButton>
#include <QWidget>

namespace dequake::app {

// Компактная встраиваемая панель для EntityInspectorDock:
// 1. Битовые флаги ИИ напарников (dequake_ai_flags) + кнопка пресета Companion Preset
// 2. Редактор сферических зон контекстных фраз (Banter Zones: dequake_zone_radius / dequake_banter_*)
class CompanionInspectorPanel final : public QWidget {
    Q_OBJECT

public:
    explicit CompanionInspectorPanel(QWidget* parent = nullptr);

    void SetEntity(const bsp::Entity* entity, bool read_only);
    void Clear();

signals:
    void propertySetRequested(int entity_index, const QString& key, const QString& value);
    void propertyRemoveRequested(int entity_index, const QString& key);

private:
    void BuildUi();
    void EmitAiFlagsFromUi();
    void ApplyCompanionPreset();
    void ClearAiFlags();
    void ApplyBanterZoneFromUi();
    void ClearBanterZone();

    int entity_index_ = -1;
    bool read_only_ = false;
    bool updating_ui_ = false;

    // Блок флагов ИИ
    QGroupBox* ai_group_ = nullptr;
    QCheckBox* chk_squad_ = nullptr;
    QCheckBox* chk_downed_ = nullptr;
    QCheckBox* chk_dodge_ = nullptr;
    QCheckBox* chk_loot_hp_ = nullptr;
    QCheckBox* chk_loot_armor_ = nullptr;
    QCheckBox* chk_loot_ammo_ = nullptr;
    QPushButton* preset_btn_ = nullptr;
    QPushButton* clear_ai_btn_ = nullptr;

    // Блок зонного триггера фраз (Banter Zone)
    QGroupBox* zone_group_ = nullptr;
    QDoubleSpinBox* zone_radius_spin_ = nullptr;
    QLineEdit* zone_npc_edit_ = nullptr;
    QLineEdit* zone_text_edit_ = nullptr;
    QLineEdit* zone_sound_edit_ = nullptr;
    QLineEdit* zone_set_dialogue_edit_ = nullptr;
    QLineEdit* zone_set_node_edit_ = nullptr;
    QPushButton* zone_apply_btn_ = nullptr;
    QPushButton* zone_clear_btn_ = nullptr;
};

} // namespace dequake::app
