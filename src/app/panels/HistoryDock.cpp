#include "HistoryDock.hpp"

#include <QColor>
#include <QFont>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QWidget>

namespace dequake::app {

HistoryDock::HistoryDock(QWidget* parent)
    : QDockWidget("History (Undo / Redo)", parent) {
    setObjectName("HistoryDock");
    setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea | Qt::BottomDockWidgetArea);

    auto* body = new QWidget(this);
    auto* lay = new QVBoxLayout(body);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(4);

    auto* btns = new QHBoxLayout();
    undo_btn_ = new QPushButton("Undo (Ctrl+Z)", body);
    redo_btn_ = new QPushButton("Redo (Ctrl+Y)", body);
    undo_btn_->setEnabled(false);
    redo_btn_->setEnabled(false);
    btns->addWidget(undo_btn_);
    btns->addWidget(redo_btn_);
    lay->addLayout(btns);

    summary_label_ = new QLabel("No map loaded", body);
    summary_label_->setStyleSheet("color: #9aa4b2; font-size: 11px;");
    lay->addWidget(summary_label_);

    list_ = new QListWidget(body);
    list_->setToolTip("Click any step to revert or jump directly to that state");
    lay->addWidget(list_, 1);

    setWidget(body);

    connect(undo_btn_, &QPushButton::clicked, this, &HistoryDock::undoRequested);
    connect(redo_btn_, &QPushButton::clicked, this, &HistoryDock::redoRequested);
    connect(list_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (!syncing_ && row >= 0) {
            emit jumpToIndexRequested(row);
        }
    });
}

void HistoryDock::SyncFromHistory(const PatchHistory& history) {
    syncing_ = true;
    QSignalBlocker b(list_);
    list_->clear();

    const auto& entries = history.Entries();
    const int cur = history.CurrentIndex();
    const int clean = history.CleanIndex();

    for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
        const auto& e = entries[static_cast<std::size_t>(i)];
        QString text = QString("%1. [%2] %3").arg(i).arg(e.timestamp, e.label);
        if (i == clean) {
            text += "  [saved]";
        }
        auto* item = new QListWidgetItem(text, list_);
        if (i == cur) {
            QFont f = item->font();
            f.setBold(true);
            item->setFont(f);
            item->setForeground(QColor(110, 231, 135));
        } else if (i > cur) {
            item->setForeground(QColor(125, 133, 148)); // Ветка Redo
        }
    }

    if (cur >= 0 && cur < list_->count()) {
        list_->setCurrentRow(cur);
        list_->scrollToItem(list_->item(cur));
    }

    undo_btn_->setEnabled(history.CanUndo());
    redo_btn_->setEnabled(history.CanRedo());
    summary_label_->setText(
        entries.empty()
            ? QString("No history")
            : QString("Step %1 / %2 (click any row to jump)").arg(cur).arg(entries.size() - 1U));

    syncing_ = false;
}

void HistoryDock::Clear() {
    syncing_ = true;
    list_->clear();
    undo_btn_->setEnabled(false);
    redo_btn_->setEnabled(false);
    summary_label_->setText("No map loaded");
    syncing_ = false;
}

} // namespace dequake::app