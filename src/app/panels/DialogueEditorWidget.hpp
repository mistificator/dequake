#pragma once

#include "panels/DialogueGraphView.hpp"
#include "panels/DialogueNodeEditorPanel.hpp"
#include "panels/ResourceBrowserWidget.hpp"
#include "rpg/DialogueTypes.hpp"
#include "rpg/RpgStateStore.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTabWidget>
#include <QWidget>

namespace dequake::app {

class DialogueEditorWidget final : public QWidget {
    Q_OBJECT

public:
    explicit DialogueEditorWidget(QWidget* parent = nullptr);
    ~DialogueEditorWidget() override;

    void SetVfs(const vfs::VirtualFileSystem* vfs, std::filesystem::path workspace_output_dir = {});
    void SetPlaytestStateProvider(std::function<rpg::RpgStateStore()> provider);
    void SetPlaytestInitialState(rpg::RpgStateStore state);
    void RefreshCatalog();
    bool OpenDialogueById(const std::string& dialogue_id);
    bool AssignSoundToCurrentNode(const QString& q2_sound_path);
    void SetCurrentNodeSound(const QString& q2_sound_path);
    bool SaveCurrentDialogue();
    bool MaybeSaveDirty();
    bool IsDirty() const noexcept { return dirty_; }

signals:
    void dialogueSaved(const QString& dialogue_id, const QString& saved_path);
    void dialogueCatalogChanged(const QString& reason);
    void openSoundBrowserRequested();
    void statusMessageRequested(const QString& message, int timeout_ms = 4000);
    void editorStatusUpdated(const QString& text);

private:
    struct DialogueEntry {
        std::string id; // Относительный путь без .dlg.json / .json (напр. "base1/corp_vance")
        std::filesystem::path disk_path;
        std::string vfs_path;
    };

    void BuildUi();
    void ScanDialoguesAndPortraits();
    void PopulateDialogueBrowser();
    void PopulatePortraitCombos();
    void PopulateNodeList(const std::string& select_node_id = {});
    void RefreshGraphView();
    void SyncControlsAndNodeEditor();
    void RefreshValidationAndPortrait();
    void UpdatePortraitPreview(const std::string& portrait_id);
    void UpdateDirtyUi();

    void OnNewDialogue(const std::string& target_folder = {});
    void OnNewFolder(const std::string& parent_folder = {});
    void OnRenameDialogue(const std::string& explicit_entry_id = {});
    void OnDuplicateDialogue(const std::string& explicit_entry_id = {});
    void OnMoveDialogue(const std::string& explicit_entry_id = {});
    void OnDeleteDialogue(const std::string& explicit_entry_id = {});
    void OnRenameFolder(const std::string& folder_path);
    void OnDeleteFolder(const std::string& folder_path);
    void OnReloadDialogue();
    void OnOpenExternalJson(const std::string& explicit_entry_id = {});
    void OnPlaytestDialogue();
    void OnEditRedirects();

    void OnAddNode();
    void OnRenameNode();
    void OnDeleteNode();
    void OnJumpToNodeRequested(const QString& target_node_id);
    void ApplyMetaFromUi();

    const DialogueEntry* FindEntryById(std::string_view id) const noexcept;
    std::string CurrentFileStemId() const;
    std::filesystem::path ResolveDiskPathForId(std::string_view id) const;
    std::vector<std::filesystem::path> CollectDialogueSearchDirs() const;
    const rpg::DialogueNode* CurrentNode() const noexcept;

    std::filesystem::path WorkspaceRootDir() const;
    std::filesystem::path WorkspaceDialoguesRootDir() const;
    std::filesystem::path WorkspaceDialoguePath(std::string_view id) const;
    QPixmap LoadPortraitPixmap(std::string_view portrait_id, int size_px) const;

    const vfs::VirtualFileSystem* vfs_ = nullptr;
    std::filesystem::path workspace_output_dir_;
    std::function<rpg::RpgStateStore()> playtest_state_provider_;
    rpg::RpgStateStore playtest_initial_state_;

    std::vector<DialogueEntry> entries_;
    std::vector<ResourceFolderEntry> folder_entries_;
    std::vector<std::string> available_portraits_;

    std::optional<rpg::DialogueAsset> current_asset_;
    std::filesystem::path current_save_path_;
    std::string current_node_id_;
    bool dirty_ = false;
    bool updating_ui_ = false;

    // Левая колонка: единый браузер диалогов (дерево / список)
    ResourceBrowserWidget* dlg_browser_ = nullptr;
    QPushButton* new_dlg_btn_ = nullptr;
    QPushButton* save_dlg_btn_ = nullptr;
    QPushButton* reload_dlg_btn_ = nullptr;
    QPushButton* playtest_btn_ = nullptr;

    // Средняя колонка: метаданные + вкладки List / Visual Graph + валидация
    QLabel* active_file_label_ = nullptr;
    QLineEdit* dialogue_id_edit_ = nullptr;
    QPushButton* change_id_btn_ = nullptr;
    QLineEdit* default_speaker_edit_ = nullptr;
    QComboBox* default_portrait_combo_ = nullptr;
    QComboBox* start_node_combo_ = nullptr;
    QPushButton* redirects_btn_ = nullptr;
    QLabel* portrait_preview_label_ = nullptr;

    QTabWidget* nodes_view_tabs_ = nullptr;
    QListWidget* node_list_ = nullptr;
    DialogueGraphView* graph_view_ = nullptr;
    QPushButton* add_node_btn_ = nullptr;
    QPushButton* rename_node_btn_ = nullptr;
    QPushButton* delete_node_btn_ = nullptr;
    QListWidget* validation_list_ = nullptr;

    // Правая колонка: выделенный компонент редактора узла и ответов
    DialogueNodeEditorPanel* node_editor_ = nullptr;
};

} // namespace dequake::app
