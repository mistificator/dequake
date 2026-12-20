#include "EntityInspectorDock.hpp"

#include <algorithm>
#include <cmath>

#include <QAbstractItemView>
#include <QColor>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QPixmap>
#include <QSignalBlocker>
#include <QSplitter>
#include <QVBoxLayout>
#include <QWidget>

namespace dequake::app {

namespace {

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

    auto* splitter = new QSplitter(Qt::Vertical, root);

    // --- Верхняя часть: фильтр и список сущностей карты ---
    auto* list_panel = new QWidget(splitter);
    auto* list_layout = new QVBoxLayout(list_panel);
    list_layout->setContentsMargins(0, 0, 0, 0);
    list_layout->setSpacing(4);

    filter_edit_ = new QLineEdit(list_panel);
    filter_edit_->setPlaceholderText("Filter by classname, target, #index...");
    filter_edit_->setClearButtonEnabled(true);
    list_layout->addWidget(filter_edit_);

    count_label_ = new QLabel("Entities: 0", list_panel);
    list_layout->addWidget(count_label_);

    entity_list_ = new QListWidget(list_panel);
    entity_list_->setUniformItemSizes(true);
    list_layout->addWidget(entity_list_);

    // --- Нижняя часть: свойства выбранной сущности ---
    auto* props_panel = new QWidget(splitter);
    auto* props_layout = new QVBoxLayout(props_panel);
    props_layout->setContentsMargins(0, 0, 0, 0);
    props_layout->setSpacing(4);

    auto* header_row = new QHBoxLayout();
    header_row->setContentsMargins(0, 0, 0, 0);

    selected_header_label_ = new QLabel("No entity selected", props_panel);
    selected_header_label_->setWordWrap(true);
    header_row->addWidget(selected_header_label_, 1);

    focus_button_ = new QPushButton("Focus (F)", props_panel);
    focus_button_->setEnabled(false);
    header_row->addWidget(focus_button_);

    props_layout->addLayout(header_row);

    properties_table_ = new QTableWidget(0, 2, props_panel);
    properties_table_->setHorizontalHeaderLabels({ "Key", "Value" });
    properties_table_->verticalHeader()->setVisible(false);
    properties_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    properties_table_->horizontalHeader()->setStretchLastSection(true);
    properties_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    properties_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    properties_table_->setAlternatingRowColors(true);
    props_layout->addWidget(properties_table_);

    splitter->addWidget(list_panel);
    splitter->addWidget(props_panel);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);

    root_layout->addWidget(splitter);
    setWidget(root);

    connect(filter_edit_, &QLineEdit::textChanged, this, &EntityInspectorDock::RebuildEntityList);

    connect(entity_list_, &QListWidget::currentItemChanged, this,
            [this](QListWidgetItem* current, QListWidgetItem* /*previous*/) {
                const int idx = current ? current->data(Qt::UserRole).toInt() : -1;
                selected_entity_index_ = idx;
                PopulatePropertiesTable(FindEntityByIndex(idx));
                emit entitySelected(idx);
            });

    connect(entity_list_, &QListWidget::itemDoubleClicked, this,
            [this](QListWidgetItem* item) {
                if (item) {
                    emit focusEntityRequested(item->data(Qt::UserRole).toInt());
                }
            });

    connect(focus_button_, &QPushButton::clicked, this, [this]() {
        if (selected_entity_index_ >= 0) {
            emit focusEntityRequested(selected_entity_index_);
        }
    });
}

void EntityInspectorDock::SetEntities(
    const std::vector<bsp::Entity>& entities,
    const config::EntityDefRegistry& registry) {
    entities_ = entities;
    registry_ = registry;
    selected_entity_index_ = -1;
    RebuildEntityList();
    PopulatePropertiesTable(nullptr);
}

void EntityInspectorDock::Clear() {
    entities_.clear();
    selected_entity_index_ = -1;
    {
        QSignalBlocker blocker(entity_list_);
        entity_list_->clear();
    }
    count_label_->setText("Entities: 0");
    PopulatePropertiesTable(nullptr);
}

void EntityInspectorDock::SelectEntity(int entity_index) {
    selected_entity_index_ = entity_index;
    const bsp::Entity* found = FindEntityByIndex(entity_index);
    PopulatePropertiesTable(found);

    QSignalBlocker blocker(entity_list_);
    if (entity_index < 0) {
        entity_list_->clearSelection();
        entity_list_->setCurrentItem(nullptr);
        return;
    }

    for (int row = 0; row < entity_list_->count(); ++row) {
        auto* item = entity_list_->item(row);
        if (item && item->data(Qt::UserRole).toInt() == entity_index) {
            entity_list_->setCurrentItem(item);
            entity_list_->scrollToItem(item, QAbstractItemView::EnsureVisible);
            return;
        }
    }

    // Сущность есть, но скрыта текущим текстовым фильтром списка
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
        const QString idx_str = QString("#%1").arg(ent.index);

        QString label = QString("%1  %2").arg(idx_str, cls);
        if (const auto tn = ent.FindProperty("targetname")) {
            label += QString("  [tn:%1]").arg(ToQString(*tn));
        }
        if (const auto tg = ent.FindProperty("target")) {
            label += QString("  -> %1").arg(ToQString(*tg));
        }

        if (!needle.isEmpty()) {
            bool matched = label.contains(needle, Qt::CaseInsensitive);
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

        auto* item = new QListWidgetItem(MakeColorSwatchIcon(def.color), label, entity_list_);
        item->setData(Qt::UserRole, ent.index);
        ++shown;

        if (ent.index == selected_entity_index_) {
            to_select = item;
        }
    }

    if (to_select) {
        entity_list_->setCurrentItem(to_select);
    }

    count_label_->setText(QString("Entities: %1 / %2").arg(shown).arg(entities_.size()));
}

void EntityInspectorDock::PopulatePropertiesTable(const bsp::Entity* entity) {
    properties_table_->setRowCount(0);

    if (!entity) {
        selected_header_label_->setText("No entity selected (LMB on AABB)");
        focus_button_->setEnabled(false);
        return;
    }

    const bool is_brush = entity->brush_model_index.has_value() && *entity->brush_model_index > 0;
    const auto def = registry_.Resolve(entity->classname, is_brush);
    const QString cat = ToQString(config::EntityCategoryName(def.category));

    selected_header_label_->setText(
        QString("<b>#%1 %2</b> [%3]")
            .arg(entity->index)
            .arg(QString::fromStdString(entity->classname))
            .arg(cat));

    const bool has_spatial_pos = entity->origin.has_value() || is_brush;
    focus_button_->setEnabled(has_spatial_pos);

    properties_table_->setRowCount(static_cast<int>(entity->properties.size()));
    for (std::size_t i = 0; i < entity->properties.size(); ++i) {
        const auto& [key, val] = entity->properties[i];
        const int row = static_cast<int>(i);
        properties_table_->setItem(row, 0, new QTableWidgetItem(QString::fromStdString(key)));
        properties_table_->setItem(row, 1, new QTableWidgetItem(QString::fromStdString(val)));
    }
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

} // namespace dequake::app