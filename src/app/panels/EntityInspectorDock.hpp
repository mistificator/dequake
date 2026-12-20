#pragma once

#include "bsp/BspTypes.hpp"
#include "config/EntityDefRegistry.hpp"

#include <unordered_map>
#include <vector>

#include <QDockWidget>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTableWidget>

namespace dequake::app {

class EntityInspectorDock final : public QDockWidget {
    Q_OBJECT

public:
    explicit EntityInspectorDock(QWidget* parent = nullptr);

    void SetEntities(const std::vector<bsp::Entity>& entities,
                     const config::EntityDefRegistry& registry);
    void UpdateEntityBoxes(const std::vector<config::EntityBox>& boxes);
    void Clear();
    void SelectEntity(int entity_index);

signals:
    void entitySelected(int entity_index);
    void focusEntityRequested(int entity_index);

private:
    void BuildUi();
    void RebuildEntityList();
    void PopulatePropertiesTable(const bsp::Entity* entity);
    const bsp::Entity* FindEntityByIndex(int entity_index) const noexcept;
    const config::EntityBox* FindBoxByEntityIndex(int entity_index) const noexcept;

    std::vector<bsp::Entity> entities_;
    std::unordered_map<int, config::EntityBox> boxes_by_entity_;
    config::EntityDefRegistry registry_;
    int selected_entity_index_ = -1;

    QLineEdit* filter_edit_ = nullptr;
    QLabel* count_label_ = nullptr;
    QListWidget* entity_list_ = nullptr;
    QLabel* selected_header_label_ = nullptr;
    QLabel* model_status_label_ = nullptr;
    QPushButton* focus_button_ = nullptr;
    QTableWidget* properties_table_ = nullptr;
};

} // namespace dequake::app
