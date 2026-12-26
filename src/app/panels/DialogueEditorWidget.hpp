#pragma once

#include "SoundPreviewPlayer.hpp"
#include "panels/DialogueGraphView.hpp"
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
#include <QPlainTextEdit>
#include <QPoint>
#include <QPushButton>
#include <QTabWidget>
#include <QTableWidget>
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
        std::string id; // Имя файла без .dlg.json / .json (ключ для поиска движком)
        std::filesystem::path disk_path;
        std::string vfs_path;
    };

    void BuildUi();
    void ScanDialoguesAndPortraits();
    void PopulateDialogueList();
    void PopulatePortraitCombos();
    void PopulateNodeList(const std::string& select_node_id = {});
    void RefreshGraphView();
    void PopulateNodeEditor();
    void PopulateChoicesTable(int select_row = -1);
    void PopulateSelectedChoiceEditor();
    void RefreshValidationAndPreview();
    void UpdatePortraitPreview(const std::string& portrait_id);
    void UpdateDirtyUi();
    void UpdateDialogueListButtons();

    void OnNewDialogue();
    void OnRenameDialogue(const std::string& explicit_entry_id = {});
    void OnDeleteDialogue(const std::string& explicit_entry_id = {});
    void OnDialogueListContextMenu(const QPoint& pos);
    void OnReloadDialogue();
    void OnOpenExternalJson();
    void OnPlaytestDialogue();
    void OnPreviewNodeSound();
    void OnAddNode();
    void OnRenameNode();
    void OnDeleteNode();
    void OnEditNodeOnEnterActions();

    void OnAddChoice();
    void OnRemoveChoice();
    void OnMoveChoice(int delta);
    void OnEditSelectedChoiceActions();
    void OnJumpToChoiceTarget();

    void ApplyMetaFromUi();
    void ApplyNodeFieldsFromUi();
    void ApplySelectedChoiceFromUi();

    std::string SelectedDialogueListId() const;
    const DialogueEntry* FindEntryById(std::string_view id) const noexcept;
    std::string CurrentFileStemId() const;

    rpg::DialogueNode* CurrentNode() noexcept;
    const rpg::DialogueNode* CurrentNode() const noexcept;
    rpg::DialogueChoice* CurrentChoice() noexcept;

    std::filesystem::path WorkspaceRootDir() const;
    std::filesystem::path WorkspaceDialoguePath(std::string_view id) const;
    QPixmap LoadPortraitPixmap(std::string_view portrait_id, int size_px) const;

    const vfs::VirtualFileSystem* vfs_ = nullptr;
    std::filesystem::path workspace_output_dir_;
    std::function<rpg::RpgStateStore()> playtest_state_provider_;
    rpg::RpgStateStore playtest_initial_state_;
    SoundPreviewPlayer sound_player_;

    std::vector<DialogueEntry> entries_;
    std::vector<std::string> available_portraits_;

    std::optional<rpg::DialogueAsset> current_asset_;
    std::filesystem::path current_save_path_;
    std::string current_node_id_;
    int selected_choice_row_ = -1;
    bool dirty_ = false;
    bool updating_ui_ = false;

    // Левая колонка: список диалогов
    QLineEdit* dlg_filter_edit_ = nullptr;
    QListWidget* dlg_list_ = nullptr;
    QPushButton* new_dlg_btn_ = nullptr;
    QPushButton* rename_dlg_btn_ = nullptr;
    QPushButton* delete_dlg_btn_ = nullptr;
    QPushButton* save_dlg_btn_ = nullptr;
    QPushButton* reload_dlg_btn_ = nullptr;
    QPushButton* open_json_btn_ = nullptr;
    QPushButton* playtest_btn_ = nullptr;

    // Средняя колонка: метаданные + вкладки List / Visual Graph + валидация
    QLabel* active_file_label_ = nullptr;
    QLineEdit* dialogue_id_edit_ = nullptr;
    QPushButton* change_id_btn_ = nullptr;
    QLineEdit* default_speaker_edit_ = nullptr;
    QComboBox* default_portrait_combo_ = nullptr;
    QComboBox* start_node_combo_ = nullptr;
    QLabel* portrait_preview_label_ = nullptr;

    QTabWidget* nodes_view_tabs_ = nullptr;
    QListWidget* node_list_ = nullptr;
    DialogueGraphView* graph_view_ = nullptr;
    QPushButton* add_node_btn_ = nullptr;
    QPushButton* rename_node_btn_ = nullptr;
    QPushButton* delete_node_btn_ = nullptr;
    QListWidget* validation_list_ = nullptr;

    // Правая колонка: редактор выбранного узла + ответы + Q2-превью
    QLineEdit* node_speaker_edit_ = nullptr;
    QComboBox* node_portrait_combo_ = nullptr;
    QLineEdit* node_sound_edit_ = nullptr;
    QPushButton* node_sound_play_btn_ = nullptr;
    QPushButton* node_sound_browse_btn_ = nullptr;
    QPushButton* node_on_enter_btn_ = nullptr;
    QPlainTextEdit* node_text_edit_ = nullptr;

    QTableWidget* choices_table_ = nullptr;
    QPushButton* add_choice_btn_ = nullptr;
    QPushButton* del_choice_btn_ = nullptr;
    QPushButton* move_choice_up_btn_ = nullptr;
    QPushButton* move_choice_down_btn_ = nullptr;

    QLineEdit* choice_text_edit_ = nullptr;
    QLineEdit* choice_cond_edit_ = nullptr;
    QComboBox* choice_next_combo_ = nullptr;
    QPushButton* choice_jump_btn_ = nullptr;
    QPushButton* choice_actions_btn_ = nullptr;

    QLabel* q2_preview_label_ = nullptr;
    QLabel* q2_budget_label_ = nullptr;
};

} // namespace dequake::app
