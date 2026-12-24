#pragma once

#include "PatchHistory.hpp"

#include <QDockWidget>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>

namespace dequake::app {

class HistoryDock final : public QDockWidget {
    Q_OBJECT

public:
    explicit HistoryDock(QWidget* parent = nullptr);

    void SyncFromHistory(const PatchHistory& history);
    void Clear();

signals:
    void undoRequested();
    void redoRequested();
    void jumpToIndexRequested(int index);

private:
    QPushButton* undo_btn_ = nullptr;
    QPushButton* redo_btn_ = nullptr;
    QLabel* summary_label_ = nullptr;
    QListWidget* list_ = nullptr;
    bool syncing_ = false;
};

} // namespace dequake::app