#pragma once

#include "rpg/DialogueTypes.hpp"

#include <string>
#include <unordered_map>

#include <QGraphicsScene>
#include <QGraphicsView>
#include <QLabel>
#include <QPushButton>
#include <QWidget>

namespace dequake::app {

class DialogueGraphNodeItem;

// Интерактивный визуальный граф диалога (QGraphicsView) с перетаскиванием карточек,
// цветными связями Безье (обычные / условные / set_node / битые) и авто-раскладкой BFS.
class DialogueGraphView final : public QWidget {
    Q_OBJECT

public:
    explicit DialogueGraphView(QWidget* parent = nullptr);

    void SetAsset(const rpg::DialogueAsset* asset, const std::string& selected_node_id = {});
    void SelectNode(const std::string& node_id, bool center_on_node = false);
    void Clear();

    void AutoLayout();
    void FitAll();

signals:
    void nodeSelected(const QString& node_id);
    void nodeDoubleClicked(const QString& node_id);
    void nodePositionChanged(const QString& node_id, float x, float y);

private:
    friend class DialogueGraphNodeItem;

    void BuildUi();
    void RebuildScene();
    void RebuildEdges();
    void NotifyNodeSelected(const std::string& node_id);
    void NotifyNodeDoubleClicked(const std::string& node_id);
    void NotifyNodeMoved(const std::string& node_id, float x, float y);

    const rpg::DialogueAsset* asset_ = nullptr;
    std::string selected_node_id_;
    bool rebuilding_ = false;

    QGraphicsScene* scene_ = nullptr;
    QGraphicsView* view_ = nullptr;
    QLabel* info_label_ = nullptr;
    QPushButton* auto_layout_btn_ = nullptr;
    QPushButton* fit_btn_ = nullptr;
    QPushButton* zoom_in_btn_ = nullptr;
    QPushButton* zoom_out_btn_ = nullptr;

    std::unordered_map<std::string, DialogueGraphNodeItem*> node_items_;
    std::vector<QGraphicsItem*> edge_items_;
};

} // namespace dequake::app