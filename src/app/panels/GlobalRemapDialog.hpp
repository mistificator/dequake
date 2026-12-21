#pragma once

#include "bsp/BspTypes.hpp"
#include "patches/GlobalRemapRules.hpp"

#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>

namespace dequake::app {

class GlobalRemapDialog final : public QDialog {
    Q_OBJECT

public:
    GlobalRemapDialog(patches::GlobalRemapRules initial_rules,
                      const std::vector<bsp::Entity>& base_map_entities,
                      std::string current_map_stem,
                      std::filesystem::path save_path,
                      QWidget* parent = nullptr);

    const patches::GlobalRemapRules& Rules() const noexcept { return rules_; }

signals:
    void applyPreviewRequested(const dequake::patches::GlobalRemapRules& rules);

private:
    void BuildUi();
    void PopulateClassCombos();
    void RebuildTable(int select_row = -1);
    void LoadRuleIntoEditor(int row);
    void CommitEditorToCurrentRule();
    void UpdateRowDisplay(int row);
    void UpdateSummaryLabel();
    void UpdateEditorEnabledState();

    int CountMatchesOnCurrentMap(const patches::RemapRule& rule) const noexcept;
    void OnAddRule();
    void OnDuplicateRule();
    void OnRemoveRule();
    void OnMoveRule(int delta);

    patches::GlobalRemapRules rules_;
    std::string current_map_stem_;
    std::filesystem::path save_path_;
    std::unordered_map<std::string, int> current_map_class_counts_;
    std::vector<std::string> current_map_classes_;

    int current_row_ = -1;
    bool syncing_editor_ = false;

    QLabel* path_label_ = nullptr;
    QLabel* summary_label_ = nullptr;
    QTableWidget* rules_table_ = nullptr;

    QPushButton* add_btn_ = nullptr;
    QPushButton* dup_btn_ = nullptr;
    QPushButton* up_btn_ = nullptr;
    QPushButton* down_btn_ = nullptr;
    QPushButton* remove_btn_ = nullptr;

    QWidget* editor_box_ = nullptr;
    QCheckBox* enabled_check_ = nullptr;
    QComboBox* from_combo_ = nullptr;
    QLabel* from_hits_label_ = nullptr;
    QComboBox* action_combo_ = nullptr;
    QComboBox* to_combo_ = nullptr;
    QComboBox* disposition_combo_ = nullptr;
    QCheckBox* immortal_check_ = nullptr;
    QLineEdit* only_maps_edit_ = nullptr;
    QLineEdit* exclude_maps_edit_ = nullptr;
    QPlainTextEdit* extra_props_edit_ = nullptr;
    QLineEdit* note_edit_ = nullptr;
};

} // namespace dequake::app