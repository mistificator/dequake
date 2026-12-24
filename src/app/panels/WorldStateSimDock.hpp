#pragma once

#include "bsp/BspTypes.hpp"
#include "rpg/RpgStateStore.hpp"

#include <string>
#include <vector>

#include <QCheckBox>
#include <QComboBox>
#include <QDockWidget>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSpinBox>

namespace dequake::app {

class WorldStateSimDock final : public QDockWidget {
    Q_OBJECT

public:
    explicit WorldStateSimDock(QWidget* parent = nullptr);

    void InspectMapEntities(const std::vector<bsp::Entity>& entities);
    void SetHiddenCountInfo(std::size_t hidden_count, std::size_t conditional_total);

    bool IsSimulationActive() const noexcept;
    const rpg::RpgStateStore& State() const noexcept { return state_; }

signals:
    void simulationChanged();

private:
    void BuildUi();
    void RebuildDiscoveredList();
    void RefreshStateSummary();

    void OnPhasePresetChanged(int phase_idx);
    void OnToggleFlag();
    void OnSetVar();
    void OnSetQuestStage();
    void OnToggleNpcDead();
    void OnResetAll();

    rpg::RpgStateStore state_;
    std::vector<std::string> discovered_flags_;
    std::vector<std::string> discovered_vars_;
    std::vector<std::string> discovered_items_;
    std::vector<std::string> discovered_quests_;
    std::vector<std::string> discovered_npcs_;

    std::size_t last_hidden_count_ = 0;
    std::size_t last_conditional_total_ = 0;

    QCheckBox* enable_check_ = nullptr;
    QLabel* stats_label_ = nullptr;
    QComboBox* phase_combo_ = nullptr;
    QPushButton* reset_btn_ = nullptr;

    QListWidget* discovered_list_ = nullptr;

    QComboBox* flag_combo_ = nullptr;
    QPushButton* toggle_flag_btn_ = nullptr;

    QComboBox* var_combo_ = nullptr;
    QSpinBox* var_val_spin_ = nullptr;
    QPushButton* set_var_btn_ = nullptr;

    QComboBox* quest_combo_ = nullptr;
    QSpinBox* quest_stage_spin_ = nullptr;
    QComboBox* quest_status_combo_ = nullptr;
    QPushButton* set_quest_btn_ = nullptr;

    QComboBox* npc_combo_ = nullptr;
    QPushButton* toggle_npc_dead_btn_ = nullptr;

    QLabel* active_summary_label_ = nullptr;
};

} // namespace dequake::app