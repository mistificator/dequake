#pragma once

#include "bsp/BspTypes.hpp"
#include "patches/GlobalRemapRules.hpp"

#include <cstddef>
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
    GlobalRemapDialog(const patches::GlobalRemapRules& initial_rules,
                      const std::vector<bsp::Entity>& current_map_entities,
                      const std::vector<std::string>& known_classnames,
                      std::string current_map_stem,
                      std::filesystem::path save_path,
                      QWidget* parent = nullptr);

    const patches::GlobalRemapRules& Rules() const noexcept { return rules_; }

signals:
    void applyPreviewRequested(const patches::GlobalRemapRules& rules);

private:
    void BuildUi(const std::vector<std::string>& known_classnames);
    void RebuildTable(int select_row = -1);
    void UpdateRowDisplay(int row);
    void PopulateEditorForRow(int row);
    void CommitEditorToRow(int row);
    void UpdateEditorEnabledState();
    void UpdateSummaryLabel();
    int CountMatchesOnCurrentMap(const patches::RemapRule& rule) const noexcept;

    void OnAddRule();
    void OnDuplicateRule();
    void OnRemoveRule();
    void OnMoveRule(int delta);

    patches::GlobalRemapRules rules_;
    std::string current_map_stem_;
    std::filesystem::path save_path_;
    std::unordered_map<std::string, int> map_class_counts_;
    std::vector<std::string> sorted_all_classes_;

    bool updating_ui_ = false;
    int selected_row_ = -1;

    QLabel* summary_label_ = nullptr;
    QTableWidget* rules_table_ = nullptr;
    QPushButton* add_btn_ = nullptr;
    QPushButton* dup_btn_ = nullptr;
    QPushButton* remove_btn_ = nullptr;
    QPushButton* move_up_btn_ = nullptr;
    QPushButton* move_down_btn_ = nullptr;

    QWidget* editor_panel_ = nullptr;
    QCheckBox* enabled_check_ = nullptr;
    QComboBox* from_combo_ = nullptr;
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
