#pragma once

#include "panels/ResourceStatusStyle.hpp"

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPoint>
#include <QToolButton>
#include <QTreeWidget>
#include <QWidget>

namespace dequake::app {

struct ResourceBrowserItem {
    std::string id;                   // Логический ID (VFS-путь для карт/моделей или относительный ID диалога)
    std::string tree_path;            // Путь с '/' для построения дерева (напр. "base1/corp_vance" или "maps/base1.bsp")
    std::string display_name;         // Опциональное имя листа (если пусто — берётся имя после последнего '/')
    std::string source_badge;         // Опциональная метка источника (напр. "q2_remaster:pak0.pak" или "archive")
    std::string tooltip;              // Подсказка при наведении
    std::filesystem::path disk_path;  // Путь на диске (если ресурс переопределён в workspace / локальный)
    bool editable = false;            // Можно ли переименовывать, перемещать и удалять средствами редактора
    ResourceModState mod_state = ResourceModState::Original; // Единый статус модификации (Original / MOD / LIVE)
};

struct ResourceFolderEntry {
    std::string path;                 // Относительный путь папки (напр. "base1" или "base1/grotto")
    std::filesystem::path disk_path;  // Каталог на диске (для управления папкой и Reveal in Explorer)
    bool editable = false;
};

struct ResourceBrowserCapabilities {
    bool allow_new_file = false;
    bool allow_new_folder = false;
    bool allow_rename = false;
    bool allow_duplicate = false;
    bool allow_move = false;
    bool allow_delete = false;           // Кастомное удаление через сигналы deleteFileRequested / deleteFolderRequested
    bool allow_delete_from_disk = true;  // Прямое удаление модифицированных файлов/папок workspace с диска (если есть disk_path)
    bool allow_open_external = false;
    bool allow_reveal_in_explorer = true;
    bool show_source_badge = true;

    QString file_noun = "Item";
    QString rename_label = "Rename...";
    QString open_external_label = "Open Externally";
    QString count_prefix = "Items";
};

// Общий виджет обзора ресурсов (карты, модели, диалоги, текстуры, звуки):
// по умолчанию отображает дерево папок, поддерживает переключение в плоский список,
// живой фильтр с авторазворотом веток, фильтр только модифицированных файлов,
// единую цветовую индикацию и удаление модифицированных файлов/папок workspace с диска.
class ResourceBrowserWidget final : public QWidget {
    Q_OBJECT

public:
    explicit ResourceBrowserWidget(QWidget* parent = nullptr);

    void SetCapabilities(ResourceBrowserCapabilities caps);
    void SetFilterPlaceholder(const QString& placeholder);

    // Позволяет встроить доп. фильтр в верхнюю строку (напр. выбор формата моделей)
    // и виджет в строку счётчика (напр. галочку Auto-Assemble)
    void AddTopFilterWidget(QWidget* widget);
    void AddCountBarWidget(QWidget* widget);

    void SetTreeMode(bool tree_mode);
    bool IsTreeMode() const noexcept { return tree_mode_; }

    void SetModifiedOnly(bool modified_only);
    bool IsModifiedOnly() const noexcept { return modified_only_; }

    void SetResources(
        std::vector<ResourceBrowserItem> items,
        std::vector<ResourceFolderEntry> explicit_folders = {});
    void Clear();

    // Подсвечивает открытый ресурс (жирным шрифтом) и/или выделяет его в дереве
    void SetActiveId(const std::string& id);
    void SelectById(const std::string& id);

    QString FilterText() const;
    void SetFilterText(const QString& text);

    std::string SelectedItemId() const;
    std::string SelectedFolderPath() const;
    bool IsSelectionFolder() const;

    // Возвращает папку для создания нового ресурса (выбранная папка или папка выбранного файла)
    std::string ContextTargetFolder() const;

    void ExpandAll();
    void CollapseAll();

signals:
    void itemActivated(const QString& id);
    void selectionChanged(const QString& id_or_folder, bool is_folder);
    void filterTextChanged(const QString& text);

    void newFileRequested(const QString& target_folder);
    void newFolderRequested(const QString& parent_folder);
    void renameFileRequested(const QString& id);
    void duplicateFileRequested(const QString& id);
    void moveFileRequested(const QString& id);
    void deleteFileRequested(const QString& id);

    void renameFolderRequested(const QString& folder_path);
    void deleteFolderRequested(const QString& folder_path);

    // Испускается после подтверждённого удаления модифицированного файла или папки с диска
    void diskResourceDeleted(const QString& id_or_folder, const QString& deleted_disk_path, bool is_folder);

    void openExternalRequested(const QString& id);
    void revealInExplorerRequested(const QString& path_or_id, bool is_folder);

    // Хук для добавления специфических пунктов в контекстное меню (напр. "+ Upper / + Head" в Model Studio)
    void customContextMenuRequested(
        QMenu* menu,
        const QString& id_or_folder,
        bool is_folder,
        bool is_empty_area);

private:
    void BuildUi();
    void RebuildView();
    void BuildTreeItems(const QString& needle, int& out_shown);
    void BuildFlatItems(const QString& needle, int& out_shown);
    void SnapshotExpandedFolders();
    void RestoreExpandedFolders();
    void ApplyActiveStyling();
    void OnContextMenu(const QPoint& pos);
    void TriggerRenameCurrent();
    void TriggerDeleteCurrent();
    void DeleteDiskResourceWithConfirm(const QString& id, const std::filesystem::path& disk_path, bool is_folder);
    void RevealPathOnDisk(const std::filesystem::path& path);

    const ResourceBrowserItem* FindItemById(std::string_view id) const noexcept;
    const ResourceFolderEntry* FindFolderByPath(std::string_view folder_path) const noexcept;

    ResourceBrowserCapabilities caps_;
    std::vector<ResourceBrowserItem> items_;
    std::vector<ResourceFolderEntry> explicit_folders_;
    std::string active_id_;
    bool tree_mode_ = true; // Дерево с папками включено по умолчанию
    bool modified_only_ = false;
    bool rebuilding_ = false;
    std::unordered_set<std::string> expanded_folders_;

    QHBoxLayout* top_filter_row_ = nullptr;
    QLineEdit* filter_edit_ = nullptr;
    QToolButton* modified_only_btn_ = nullptr;
    QToolButton* tree_mode_btn_ = nullptr;

    QHBoxLayout* count_row_ = nullptr;
    QLabel* count_label_ = nullptr;

    QTreeWidget* tree_ = nullptr;
};

} // namespace dequake::app
