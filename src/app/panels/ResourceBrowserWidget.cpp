#include "panels/ResourceBrowserWidget.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <map>
#include <unordered_map>

#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QDesktopServices>
#include <QFont>
#include <QHeaderView>
#include <QKeySequence>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStyle>
#include <QUrl>
#include <QVBoxLayout>

namespace dequake::app {

namespace {

constexpr int kRoleId        = Qt::UserRole;
constexpr int kRoleIsFolder  = Qt::UserRole + 1;
constexpr int kRoleEditable  = Qt::UserRole + 2;
constexpr int kRoleDiskPath  = Qt::UserRole + 3;

QString PathToQString(const std::filesystem::path& p) {
    return QString::fromStdU16String(p.u16string());
}

std::filesystem::path QStringToPath(const QString& s) {
    return s.isEmpty() ? std::filesystem::path{} : std::filesystem::path(s.toStdU16String());
}

std::vector<std::string> SplitPathSegments(std::string_view path) {
    std::vector<std::string> parts;
    std::size_t pos = 0;
    while (pos < path.size()) {
        const std::size_t slash = path.find('/', pos);
        const std::size_t len = (slash == std::string_view::npos) ? (path.size() - pos) : (slash - pos);
        if (len > 0) {
            parts.emplace_back(path.substr(pos, len));
        }
        if (slash == std::string_view::npos) break;
        pos = slash + 1U;
    }
    return parts;
}

std::string ParentFolderOf(std::string_view norm_path) {
    const std::size_t slash = norm_path.rfind('/');
    return (slash == std::string_view::npos) ? std::string{} : std::string(norm_path.substr(0, slash));
}

} // namespace

ResourceBrowserWidget::ResourceBrowserWidget(QWidget* parent)
    : QWidget(parent) {
    BuildUi();
}

void ResourceBrowserWidget::BuildUi() {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);

    top_filter_row_ = new QHBoxLayout();
    top_filter_row_->setSpacing(4);

    filter_edit_ = new QLineEdit(this);
    filter_edit_->setPlaceholderText("Filter...");
    filter_edit_->setClearButtonEnabled(true);
    top_filter_row_->addWidget(filter_edit_, 1);

    tree_mode_btn_ = new QToolButton(this);
    tree_mode_btn_->setCheckable(true);
    tree_mode_btn_->setChecked(true);
    tree_mode_btn_->setText("Tree");
    tree_mode_btn_->setToolTip("Toggle folder tree view / flat list view");
    tree_mode_btn_->setAutoRaise(false);
    tree_mode_btn_->setFixedHeight(24);
    top_filter_row_->addWidget(tree_mode_btn_);
    layout->addLayout(top_filter_row_);

    count_row_ = new QHBoxLayout();
    count_row_->setSpacing(4);
    count_label_ = new QLabel("Items: 0", this);
    count_label_->setStyleSheet("color: #9aa4b2; font-size: 11px;");
    count_row_->addWidget(count_label_, 1);
    layout->addLayout(count_row_);

    tree_ = new QTreeWidget(this);
    tree_->setHeaderHidden(true);
    tree_->setUniformRowHeights(true);
    tree_->setAnimated(false);
    tree_->setSelectionMode(QAbstractItemView::SingleSelection);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    tree_->setRootIsDecorated(true);
    tree_->setIndentation(16);
    tree_->header()->setStretchLastSection(true);
    layout->addWidget(tree_, 1);

    // Горячие клавиши внутри дерева
    auto* open_sc = new QShortcut(QKeySequence(Qt::Key_Return), tree_);
    open_sc->setContext(Qt::WidgetShortcut);
    connect(open_sc, &QShortcut::activated, this, [this]() {
        if (auto* item = tree_->currentItem()) {
            if (item->data(0, kRoleIsFolder).toBool()) {
                item->setExpanded(!item->isExpanded());
            } else {
                const QString id = item->data(0, kRoleId).toString();
                if (!id.isEmpty()) {
                    emit itemActivated(id);
                }
            }
        }
    });

    auto* rename_sc = new QShortcut(QKeySequence(Qt::Key_F2), tree_);
    rename_sc->setContext(Qt::WidgetShortcut);
    connect(rename_sc, &QShortcut::activated, this, &ResourceBrowserWidget::TriggerRenameCurrent);

    auto* delete_sc = new QShortcut(QKeySequence::Delete, tree_);
    delete_sc->setContext(Qt::WidgetShortcut);
    connect(delete_sc, &QShortcut::activated, this, &ResourceBrowserWidget::TriggerDeleteCurrent);

    connect(filter_edit_, &QLineEdit::textChanged, this, [this](const QString& text) {
        RebuildView();
        emit filterTextChanged(text);
    });

    connect(tree_mode_btn_, &QToolButton::toggled, this, [this](bool checked) {
        SetTreeMode(checked);
    });

    connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* cur, QTreeWidgetItem*) {
        if (rebuilding_) return;
        if (!cur) {
            emit selectionChanged(QString{}, false);
            return;
        }
        emit selectionChanged(cur->data(0, kRoleId).toString(), cur->data(0, kRoleIsFolder).toBool());
    });

    connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item, int) {
        if (!item || item->data(0, kRoleIsFolder).toBool()) {
            return;
        }
        const QString id = item->data(0, kRoleId).toString();
        if (!id.isEmpty()) {
            emit itemActivated(id);
        }
    });

    connect(tree_, &QWidget::customContextMenuRequested, this, &ResourceBrowserWidget::OnContextMenu);
}

void ResourceBrowserWidget::SetCapabilities(ResourceBrowserCapabilities caps) {
    caps_ = std::move(caps);
    RebuildView();
}

void ResourceBrowserWidget::SetFilterPlaceholder(const QString& placeholder) {
    filter_edit_->setPlaceholderText(placeholder);
}

void ResourceBrowserWidget::AddTopFilterWidget(QWidget* widget) {
    if (widget && top_filter_row_) {
        top_filter_row_->insertWidget(0, widget);
    }
}

void ResourceBrowserWidget::AddCountBarWidget(QWidget* widget) {
    if (widget && count_row_) {
        count_row_->addWidget(widget);
    }
}

void ResourceBrowserWidget::SetTreeMode(bool tree_mode) {
    if (tree_mode_ == tree_mode) {
        return;
    }
    if (tree_mode_ && filter_edit_->text().trimmed().isEmpty()) {
        SnapshotExpandedFolders();
    }
    tree_mode_ = tree_mode;
    {
        QSignalBlocker b(tree_mode_btn_);
        tree_mode_btn_->setChecked(tree_mode_);
        tree_mode_btn_->setText(tree_mode_ ? "Tree" : "List");
    }
    tree_->setRootIsDecorated(tree_mode_);
    tree_->setItemsExpandable(tree_mode_);
    tree_->setIndentation(tree_mode_ ? 16 : 0);
    RebuildView();
}

void ResourceBrowserWidget::SetResources(
    std::vector<ResourceBrowserItem> items,
    std::vector<ResourceFolderEntry> explicit_folders) {
    if (tree_mode_ && filter_edit_->text().trimmed().isEmpty()) {
        SnapshotExpandedFolders();
    }
    items_ = std::move(items);
    explicit_folders_ = std::move(explicit_folders);
    RebuildView();
}

void ResourceBrowserWidget::Clear() {
    items_.clear();
    explicit_folders_.clear();
    active_id_.clear();
    expanded_folders_.clear();
    RebuildView();
}

void ResourceBrowserWidget::SetActiveId(const std::string& id) {
    active_id_ = id;
    ApplyActiveStyling();
}

void ResourceBrowserWidget::SelectById(const std::string& id) {
    if (id.empty()) return;
    const QString target = QString::fromStdString(id);
    QTreeWidgetItemIterator it(tree_);
    while (*it) {
        QTreeWidgetItem* node = *it;
        if (!node->data(0, kRoleIsFolder).toBool() && node->data(0, kRoleId).toString() == target) {
            QSignalBlocker b(tree_);
            for (QTreeWidgetItem* p = node->parent(); p; p = p->parent()) {
                p->setExpanded(true);
            }
            tree_->setCurrentItem(node);
            tree_->scrollToItem(node);
            return;
        }
        ++it;
    }
}

QString ResourceBrowserWidget::FilterText() const {
    return filter_edit_->text();
}

void ResourceBrowserWidget::SetFilterText(const QString& text) {
    filter_edit_->setText(text);
}

std::string ResourceBrowserWidget::SelectedItemId() const {
    if (const QTreeWidgetItem* cur = tree_->currentItem()) {
        if (!cur->data(0, kRoleIsFolder).toBool()) {
            return cur->data(0, kRoleId).toString().toStdString();
        }
    }
    return {};
}

std::string ResourceBrowserWidget::SelectedFolderPath() const {
    if (const QTreeWidgetItem* cur = tree_->currentItem()) {
        if (cur->data(0, kRoleIsFolder).toBool()) {
            return cur->data(0, kRoleId).toString().toStdString();
        }
    }
    return {};
}

bool ResourceBrowserWidget::IsSelectionFolder() const {
    const QTreeWidgetItem* cur = tree_->currentItem();
    return cur && cur->data(0, kRoleIsFolder).toBool();
}

std::string ResourceBrowserWidget::ContextTargetFolder() const {
    const QTreeWidgetItem* cur = tree_->currentItem();
    if (!cur) return {};
    if (cur->data(0, kRoleIsFolder).toBool()) {
        return cur->data(0, kRoleId).toString().toStdString();
    }
    const std::string id = cur->data(0, kRoleId).toString().toStdString();
    if (const auto* item = FindItemById(id)) {
        const std::string norm = util::NormalizeVirtualPath(item->tree_path.empty() ? item->id : item->tree_path);
        return ParentFolderOf(norm);
    }
    return {};
}

void ResourceBrowserWidget::ExpandAll() {
    tree_->expandAll();
}

void ResourceBrowserWidget::CollapseAll() {
    tree_->collapseAll();
}

const ResourceBrowserItem* ResourceBrowserWidget::FindItemById(std::string_view id) const noexcept {
    for (const auto& item : items_) {
        if (item.id == id) return &item;
    }
    return nullptr;
}

const ResourceFolderEntry* ResourceBrowserWidget::FindFolderByPath(std::string_view folder_path) const noexcept {
    const std::string norm = util::NormalizeVirtualPath(folder_path);
    for (const auto& f : explicit_folders_) {
        if (util::NormalizeVirtualPath(f.path) == norm) return &f;
    }
    return nullptr;
}

void ResourceBrowserWidget::SnapshotExpandedFolders() {
    if (!tree_ || tree_->topLevelItemCount() == 0) {
        return;
    }
    expanded_folders_.clear();
    QTreeWidgetItemIterator it(tree_);
    while (*it) {
        QTreeWidgetItem* node = *it;
        if (node->data(0, kRoleIsFolder).toBool() && node->isExpanded()) {
            expanded_folders_.insert(node->data(0, kRoleId).toString().toStdString());
        }
        ++it;
    }
}

void ResourceBrowserWidget::RestoreExpandedFolders() {
    if (expanded_folders_.empty()) {
        // При первом заполнении автоматически раскрываем 1-й уровень, если корневых папок немного
        if (tree_->topLevelItemCount() <= 4) {
            for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
                QTreeWidgetItem* top = tree_->topLevelItem(i);
                if (top && top->data(0, kRoleIsFolder).toBool()) {
                    top->setExpanded(true);
                }
            }
        }
        return;
    }

    QTreeWidgetItemIterator it(tree_);
    while (*it) {
        QTreeWidgetItem* node = *it;
        if (node->data(0, kRoleIsFolder).toBool()) {
            const std::string path = node->data(0, kRoleId).toString().toStdString();
            if (expanded_folders_.contains(path)) {
                node->setExpanded(true);
            }
        }
        ++it;
    }
}

void ResourceBrowserWidget::ApplyActiveStyling() {
    QTreeWidgetItemIterator it(tree_);
    while (*it) {
        QTreeWidgetItem* node = *it;
        if (!node->data(0, kRoleIsFolder).toBool()) {
            const bool is_active =
                !active_id_.empty() &&
                node->data(0, kRoleId).toString().toStdString() == active_id_;
            QFont f = node->font(0);
            f.setBold(is_active);
            node->setFont(0, f);
        }
        ++it;
    }
}

void ResourceBrowserWidget::RebuildView() {
    const std::string prev_sel_id = SelectedItemId();
    const std::string prev_sel_folder = SelectedFolderPath();
    const QString needle = filter_edit_->text().trimmed();

    rebuilding_ = true;
    QSignalBlocker b(tree_);
    tree_->clear();

    int shown = 0;
    if (tree_mode_) {
        BuildTreeItems(needle, shown);
    } else {
        BuildFlatItems(needle, shown);
    }

    ApplyActiveStyling();

    if (tree_mode_) {
        if (!needle.isEmpty()) {
            tree_->expandAll();
        } else {
            RestoreExpandedFolders();
        }
    }

    // Восстанавливаем выделение
    if (!prev_sel_id.empty()) {
        SelectById(prev_sel_id);
    } else if (!prev_sel_folder.empty() && tree_mode_) {
        const QString target = QString::fromStdString(prev_sel_folder);
        QTreeWidgetItemIterator it(tree_);
        while (*it) {
            if ((*it)->data(0, kRoleIsFolder).toBool() && (*it)->data(0, kRoleId).toString() == target) {
                tree_->setCurrentItem(*it);
                break;
            }
            ++it;
        }
    } else if (!active_id_.empty()) {
        SelectById(active_id_);
    }

    rebuilding_ = false;

    count_label_->setText(
        QString("%1: %2 / %3")
            .arg(caps_.count_prefix)
            .arg(shown)
            .arg(items_.size()));
}

void ResourceBrowserWidget::BuildFlatItems(const QString& needle, int& out_shown) {
    const QIcon file_icon = style()->standardIcon(QStyle::SP_FileIcon);
    std::vector<const ResourceBrowserItem*> sorted;
    sorted.reserve(items_.size());
    for (const auto& item : items_) {
        sorted.push_back(&item);
    }
    std::sort(sorted.begin(), sorted.end(), [](const ResourceBrowserItem* a, const ResourceBrowserItem* b) {
        return util::ToLowerAscii(a->tree_path.empty() ? a->id : a->tree_path) <
               util::ToLowerAscii(b->tree_path.empty() ? b->id : b->tree_path);
    });

    for (const auto* item : sorted) {
        const std::string& full_path = item->tree_path.empty() ? item->id : item->tree_path;
        const QString qpath = QString::fromStdString(full_path);
        const QString qsrc = QString::fromStdString(item->source_badge);
        if (!needle.isEmpty() &&
            !qpath.contains(needle, Qt::CaseInsensitive) &&
            !qsrc.contains(needle, Qt::CaseInsensitive)) {
            continue;
        }

        QString label = qpath;
        if (caps_.show_source_badge && !qsrc.isEmpty()) {
            label += QString("  [%1]").arg(qsrc);
        }

        auto* node = new QTreeWidgetItem(tree_);
        node->setText(0, label);
        node->setIcon(0, file_icon);
        node->setData(0, kRoleId, QString::fromStdString(item->id));
        node->setData(0, kRoleIsFolder, false);
        node->setData(0, kRoleEditable, item->editable);
        if (!item->disk_path.empty()) {
            node->setData(0, kRoleDiskPath, PathToQString(item->disk_path));
        }
        if (!item->tooltip.empty()) {
            node->setToolTip(0, QString::fromStdString(item->tooltip));
        } else {
            node->setToolTip(0, label);
        }
        if (!item->editable && caps_.allow_delete) {
            node->setForeground(0, QColor(148, 163, 184));
        }
        ++out_shown;
    }
}

void ResourceBrowserWidget::BuildTreeItems(const QString& needle, int& out_shown) {
    const QIcon dir_icon = style()->standardIcon(QStyle::SP_DirIcon);
    const QIcon file_icon = style()->standardIcon(QStyle::SP_FileIcon);

    struct FolderMeta {
        std::filesystem::path disk_path;
        bool editable = false;
    };
    std::unordered_map<std::string, FolderMeta> folder_meta;
    for (const auto& f : explicit_folders_) {
        const std::string norm = util::NormalizeVirtualPath(f.path);
        if (!norm.empty()) {
            folder_meta[norm] = FolderMeta{ f.disk_path, f.editable };
        }
    }

    // Наследуем метаданные редактируемых папок от их файлов на диске
    for (const auto& item : items_) {
        if (!item.editable || item.disk_path.empty()) continue;
        const std::string norm = util::NormalizeVirtualPath(item.tree_path.empty() ? item.id : item.tree_path);
        std::string cur_folder = ParentFolderOf(norm);
        std::filesystem::path cur_disk = item.disk_path.parent_path();
        while (!cur_folder.empty()) {
            auto& meta = folder_meta[cur_folder];
            meta.editable = true;
            if (meta.disk_path.empty()) {
                meta.disk_path = cur_disk;
            }
            cur_folder = ParentFolderOf(cur_folder);
            cur_disk = cur_disk.parent_path();
        }
    }

    std::unordered_map<std::string, QTreeWidgetItem*> folder_nodes;

    auto ensure_folder_node = [&](const std::vector<std::string>& segments, std::size_t depth) -> QTreeWidgetItem* {
        QTreeWidgetItem* parent = nullptr;
        std::string accum;
        for (std::size_t i = 0; i < depth; ++i) {
            if (!accum.empty()) accum.push_back('/');
            accum += segments[i];

            const auto it = folder_nodes.find(accum);
            if (it != folder_nodes.end()) {
                parent = it->second;
                continue;
            }

            QTreeWidgetItem* fnode = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree_);
            fnode->setText(0, QString::fromStdString(segments[i]));
            fnode->setIcon(0, dir_icon);
            fnode->setData(0, kRoleId, QString::fromStdString(accum));
            fnode->setData(0, kRoleIsFolder, true);

            const auto mit = folder_meta.find(accum);
            const bool is_edit = (mit != folder_meta.end()) && mit->second.editable;
            fnode->setData(0, kRoleEditable, is_edit);
            if (mit != folder_meta.end() && !mit->second.disk_path.empty()) {
                fnode->setData(0, kRoleDiskPath, PathToQString(mit->second.disk_path));
                fnode->setToolTip(0, PathToQString(mit->second.disk_path));
            } else {
                fnode->setToolTip(0, QString::fromStdString(accum));
            }

            folder_nodes.emplace(accum, fnode);
            parent = fnode;
        }
        return parent;
    };

    // 1. Сначала создаём явные (в том числе пустые) папки, отсортированные по пути
    std::vector<std::string> sorted_folders;
    sorted_folders.reserve(explicit_folders_.size());
    for (const auto& f : explicit_folders_) {
        const std::string norm = util::NormalizeVirtualPath(f.path);
        if (norm.empty()) continue;
        if (!needle.isEmpty() && !QString::fromStdString(norm).contains(needle, Qt::CaseInsensitive)) {
            continue;
        }
        sorted_folders.push_back(norm);
    }
    std::sort(sorted_folders.begin(), sorted_folders.end());
    for (const auto& fp : sorted_folders) {
        const auto segs = SplitPathSegments(fp);
        if (!segs.empty()) {
            ensure_folder_node(segs, segs.size());
        }
    }

    // 2. Затем вставляем отфильтрованные файлы (сортировка: папки выше файлов)
    std::vector<const ResourceBrowserItem*> sorted_items;
    sorted_items.reserve(items_.size());
    for (const auto& item : items_) {
        sorted_items.push_back(&item);
    }
    std::sort(sorted_items.begin(), sorted_items.end(), [](const ResourceBrowserItem* a, const ResourceBrowserItem* b) {
        const std::string pa = util::ToLowerAscii(a->tree_path.empty() ? a->id : a->tree_path);
        const std::string pb = util::ToLowerAscii(b->tree_path.empty() ? b->id : b->tree_path);
        const std::string da = ParentFolderOf(pa);
        const std::string db = ParentFolderOf(pb);
        if (da != db) return da < db;
        return pa < pb;
    });

    for (const auto* item : sorted_items) {
        const std::string norm_path = util::NormalizeVirtualPath(
            item->tree_path.empty() ? item->id : item->tree_path);
        const QString qfull = QString::fromStdString(norm_path);
        const QString qsrc = QString::fromStdString(item->source_badge);
        if (!needle.isEmpty() &&
            !qfull.contains(needle, Qt::CaseInsensitive) &&
            !qsrc.contains(needle, Qt::CaseInsensitive)) {
            continue;
        }

        const auto segs = SplitPathSegments(norm_path);
        QTreeWidgetItem* parent = (segs.size() > 1U)
            ? ensure_folder_node(segs, segs.size() - 1U)
            : nullptr;

        const std::string leaf = !item->display_name.empty()
            ? item->display_name
            : (segs.empty() ? item->id : segs.back());

        QString label = QString::fromStdString(leaf);
        if (caps_.show_source_badge && !qsrc.isEmpty()) {
            label += QString("  [%1]").arg(qsrc);
        }

        QTreeWidgetItem* node = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree_);
        node->setText(0, label);
        node->setIcon(0, file_icon);
        node->setData(0, kRoleId, QString::fromStdString(item->id));
        node->setData(0, kRoleIsFolder, false);
        node->setData(0, kRoleEditable, item->editable);
        if (!item->disk_path.empty()) {
            node->setData(0, kRoleDiskPath, PathToQString(item->disk_path));
        }
        if (!item->tooltip.empty()) {
            node->setToolTip(0, QString::fromStdString(item->tooltip));
        } else {
            node->setToolTip(0, qsrc.isEmpty() ? qfull : QString("%1  [%2]").arg(qfull, qsrc));
        }
        if (!item->editable && caps_.allow_delete) {
            node->setForeground(0, QColor(148, 163, 184));
        }
        ++out_shown;
    }

    // Упорядочиваем дочерние элементы внутри каждой ветки: сначала папки, затем файлы
    auto reorder_children = [](auto&& self, QTreeWidgetItem* parent_item, QTreeWidget* root_tree) -> void {
        const int cnt = parent_item ? parent_item->childCount() : root_tree->topLevelItemCount();
        std::vector<QTreeWidgetItem*> folders;
        std::vector<QTreeWidgetItem*> files;
        folders.reserve(static_cast<std::size_t>(cnt));
        files.reserve(static_cast<std::size_t>(cnt));

        for (int i = 0; i < cnt; ++i) {
            QTreeWidgetItem* ch = parent_item ? parent_item->takeChild(0) : root_tree->takeTopLevelItem(0);
            if (!ch) continue;
            if (ch->data(0, kRoleIsFolder).toBool()) {
                self(self, ch, root_tree);
                folders.push_back(ch);
            } else {
                files.push_back(ch);
            }
        }

        auto by_text = [](const QTreeWidgetItem* a, const QTreeWidgetItem* b) {
            return a->text(0).compare(b->text(0), Qt::CaseInsensitive) < 0;
        };
        std::sort(folders.begin(), folders.end(), by_text);
        std::sort(files.begin(), files.end(), by_text);

        for (QTreeWidgetItem* f : folders) {
            if (parent_item) parent_item->addChild(f);
            else root_tree->addTopLevelItem(f);
        }
        for (QTreeWidgetItem* f : files) {
            if (parent_item) parent_item->addChild(f);
            else root_tree->addTopLevelItem(f);
        }
    };
    reorder_children(reorder_children, nullptr, tree_);
}

void ResourceBrowserWidget::TriggerRenameCurrent() {
    if (!caps_.allow_rename) return;
    QTreeWidgetItem* cur = tree_->currentItem();
    if (!cur) return;
    const QString id = cur->data(0, kRoleId).toString();
    if (id.isEmpty()) return;

    if (cur->data(0, kRoleIsFolder).toBool()) {
        if (cur->data(0, kRoleEditable).toBool()) {
            emit renameFolderRequested(id);
        }
    } else {
        emit renameFileRequested(id);
    }
}

void ResourceBrowserWidget::TriggerDeleteCurrent() {
    if (!caps_.allow_delete) return;
    QTreeWidgetItem* cur = tree_->currentItem();
    if (!cur || !cur->data(0, kRoleEditable).toBool()) return;
    const QString id = cur->data(0, kRoleId).toString();
    if (id.isEmpty()) return;

    if (cur->data(0, kRoleIsFolder).toBool()) {
        emit deleteFolderRequested(id);
    } else {
        emit deleteFileRequested(id);
    }
}

void ResourceBrowserWidget::RevealPathOnDisk(const std::filesystem::path& path) {
    if (path.empty()) return;
    std::error_code ec;
    const auto target = std::filesystem::is_directory(path, ec) ? path : path.parent_path();
    if (!target.empty() && std::filesystem::exists(target, ec)) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(PathToQString(target)));
    }
}

void ResourceBrowserWidget::OnContextMenu(const QPoint& pos) {
    QTreeWidgetItem* item = tree_->itemAt(pos);
    if (item) {
        tree_->setCurrentItem(item);
    }

    QMenu menu(this);
    const bool is_empty = (item == nullptr);
    const bool is_folder = item && item->data(0, kRoleIsFolder).toBool();
    const bool is_editable = item && item->data(0, kRoleEditable).toBool();
    const QString id = item ? item->data(0, kRoleId).toString() : QString{};
    const std::filesystem::path disk_path = item ? QStringToPath(item->data(0, kRoleDiskPath).toString())
                                                 : std::filesystem::path{};

    const QString target_folder = is_empty
        ? QString{}
        : (is_folder ? id : QString::fromStdString(ParentFolderOf(util::NormalizeVirtualPath(
              [&]() {
                  if (const auto* it = FindItemById(id.toStdString())) {
                      return it->tree_path.empty() ? it->id : it->tree_path;
                  }
                  return id.toStdString();
              }()))));

    if (!is_empty && !is_folder) {
        // --- Меню для файла ---
        QAction* open_act = menu.addAction("Open");
        QFont bold = open_act->font();
        bold.setBold(true);
        open_act->setFont(bold);
        connect(open_act, &QAction::triggered, this, [this, id]() {
            emit itemActivated(id);
        });

        emit customContextMenuRequested(&menu, id, false, false);

        if (caps_.allow_new_file || caps_.allow_new_folder) {
            menu.addSeparator();
            if (caps_.allow_new_file) {
                QAction* nf = menu.addAction(
                    target_folder.isEmpty()
                        ? QString("New %1...").arg(caps_.file_noun)
                        : QString("New %1 in '%2'...").arg(caps_.file_noun, target_folder));
                connect(nf, &QAction::triggered, this, [this, target_folder]() {
                    emit newFileRequested(target_folder);
                });
            }
            if (caps_.allow_new_folder) {
                QAction* nd = menu.addAction("New Folder...");
                connect(nd, &QAction::triggered, this, [this, target_folder]() {
                    emit newFolderRequested(target_folder);
                });
            }
        }

        if (caps_.allow_rename || caps_.allow_duplicate || caps_.allow_move || caps_.allow_delete) {
            menu.addSeparator();
            if (caps_.allow_rename) {
                QAction* ren = menu.addAction(caps_.rename_label + " (F2)");
                connect(ren, &QAction::triggered, this, [this, id]() {
                    emit renameFileRequested(id);
                });
            }
            if (caps_.allow_duplicate) {
                QAction* dup = menu.addAction(QString("Duplicate %1...").arg(caps_.file_noun));
                connect(dup, &QAction::triggered, this, [this, id]() {
                    emit duplicateFileRequested(id);
                });
            }
            if (caps_.allow_move) {
                QAction* mv = menu.addAction("Move to Folder...");
                mv->setEnabled(is_editable);
                connect(mv, &QAction::triggered, this, [this, id]() {
                    emit moveFileRequested(id);
                });
            }
            if (caps_.allow_delete) {
                QAction* del = menu.addAction("Delete... (Del)");
                del->setEnabled(is_editable);
                connect(del, &QAction::triggered, this, [this, id]() {
                    emit deleteFileRequested(id);
                });
            }
        }

        menu.addSeparator();
        if (caps_.allow_open_external) {
            QAction* ext = menu.addAction(caps_.open_external_label);
            ext->setEnabled(!disk_path.empty());
            connect(ext, &QAction::triggered, this, [this, id]() {
                emit openExternalRequested(id);
            });
        }
        if (caps_.allow_reveal_in_explorer && !disk_path.empty()) {
            QAction* rev = menu.addAction("Reveal in Explorer");
            connect(rev, &QAction::triggered, this, [this, disk_path, id]() {
                RevealPathOnDisk(disk_path);
                emit revealInExplorerRequested(id, false);
            });
        }
        QAction* copy_act = menu.addAction("Copy Path / ID");
        connect(copy_act, &QAction::triggered, this, [id]() {
            if (auto* cb = QApplication::clipboard()) {
                cb->setText(id);
            }
        });
    } else if (is_folder) {
        // --- Меню для папки ---
        QAction* toggle_act = menu.addAction(item->isExpanded() ? "Collapse Folder" : "Expand Folder");
        connect(toggle_act, &QAction::triggered, this, [item]() {
            item->setExpanded(!item->isExpanded());
        });

        emit customContextMenuRequested(&menu, id, true, false);

        if (caps_.allow_new_file || caps_.allow_new_folder) {
            menu.addSeparator();
            if (caps_.allow_new_file) {
                QAction* nf = menu.addAction(QString("New %1 Here...").arg(caps_.file_noun));
                connect(nf, &QAction::triggered, this, [this, id]() {
                    emit newFileRequested(id);
                });
            }
            if (caps_.allow_new_folder) {
                QAction* nd = menu.addAction("New Subfolder...");
                connect(nd, &QAction::triggered, this, [this, id]() {
                    emit newFolderRequested(id);
                });
            }
        }

        if (caps_.allow_rename || caps_.allow_delete) {
            menu.addSeparator();
            if (caps_.allow_rename) {
                QAction* ren = menu.addAction("Rename Folder... (F2)");
                ren->setEnabled(is_editable);
                connect(ren, &QAction::triggered, this, [this, id]() {
                    emit renameFolderRequested(id);
                });
            }
            if (caps_.allow_delete) {
                QAction* del = menu.addAction("Delete Folder... (Del)");
                del->setEnabled(is_editable);
                connect(del, &QAction::triggered, this, [this, id]() {
                    emit deleteFolderRequested(id);
                });
            }
        }

        menu.addSeparator();
        if (caps_.allow_reveal_in_explorer && !disk_path.empty()) {
            QAction* rev = menu.addAction("Reveal Folder in Explorer");
            connect(rev, &QAction::triggered, this, [this, disk_path, id]() {
                RevealPathOnDisk(disk_path);
                emit revealInExplorerRequested(id, true);
            });
        }
        QAction* copy_act = menu.addAction("Copy Folder Path");
        connect(copy_act, &QAction::triggered, this, [id]() {
            if (auto* cb = QApplication::clipboard()) {
                cb->setText(id);
            }
        });
    } else {
        // --- Меню на пустом пространстве ---
        if (caps_.allow_new_file) {
            QAction* nf = menu.addAction(QString("New %1...").arg(caps_.file_noun));
            connect(nf, &QAction::triggered, this, [this]() {
                emit newFileRequested(QString{});
            });
        }
        if (caps_.allow_new_folder) {
            QAction* nd = menu.addAction("New Folder...");
            connect(nd, &QAction::triggered, this, [this]() {
                emit newFolderRequested(QString{});
            });
        }
        emit customContextMenuRequested(&menu, QString{}, false, true);
    }

    if (tree_mode_ && tree_->topLevelItemCount() > 0) {
        menu.addSeparator();
        QAction* exp_all = menu.addAction("Expand All");
        connect(exp_all, &QAction::triggered, this, &ResourceBrowserWidget::ExpandAll);
        QAction* col_all = menu.addAction("Collapse All");
        connect(col_all, &QAction::triggered, this, &ResourceBrowserWidget::CollapseAll);
    }

    if (!menu.isEmpty()) {
        menu.exec(tree_->viewport()->mapToGlobal(pos));
    }
}

} // namespace dequake::app