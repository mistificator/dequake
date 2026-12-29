#pragma once

#include "SoundPreviewPlayer.hpp"
#include "rpg/DialogueTypes.hpp"
#include "rpg/RpgStateStore.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <functional>
#include <string>
#include <vector>

#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QWidget>

namespace dequake::app {

// Правая панель редактора диалогов: редактирование выбранного узла,
// вариантов ответа, списка действий (on_enter / choice.actions),
// прослушка звука и живое превью окна Quake II (SVC_LAYOUT).
class DialogueNodeEditorPanel final : public QWidget {
    Q_OBJECT

public:
    explicit DialogueNodeEditorPanel(QWidget* parent = nullptr);
    ~DialogueNodeEditorPanel() override;

    void SetVfs(const vfs::VirtualFileSystem* vfs);
    void SetPlaytestStateProvider(std::function<rpg::RpgStateStore()> provider);
    void SetPlaytestInitialState(rpg::RpgStateStore state);
    void SetAvailablePortraits(const std::vector<std::string>& portraits);
    void SetAvailableDialogues(const std::vector<std::string>& dialogue_ids);
    void SetNodeIds(const std::vector<std::string>& node_ids);

    void SetContext(rpg::DialogueAsset* asset, const std::string& node_id);
    void RefreshPreview();

    bool AssignSoundToCurrentNode(const QString& q2_sound_path);
    void FocusTextEdit();
    void StopSoundPreview();

signals:
    void nodeContentModified();
    void choicesCountChanged();
    void jumpToNodeRequested(const QString& target_node_id);
    void openSoundBrowserRequested();
    void statusMessageRequested(const QString& message, int timeout_ms = 4000);

private:
    void BuildUi();
    void RebuildNextTargetCombo();
    void PopulateNodeFields();
    void PopulateChoicesTable(int select_row = -1);
    void PopulateSelectedChoiceEditor();

    void ApplyNodeFieldsFromUi();
    void ApplySelectedChoiceFromUi();

    void OnPreviewNodeSound();
    void OnEditNodeOnEnterActions();
    void OnAddChoice();
    void OnRemoveChoice();
    void OnMoveChoice(int delta);
    void OnEditSelectedChoiceActions();
    void OnJumpToChoiceTarget();

    rpg::DialogueNode* CurrentNode() noexcept;
    const rpg::DialogueNode* CurrentNode() const noexcept;
    rpg::DialogueChoice* CurrentChoice() noexcept;

    const vfs::VirtualFileSystem* vfs_ = nullptr;
    std::function<rpg::RpgStateStore()> playtest_state_provider_;
    rpg::RpgStateStore playtest_initial_state_;
    SoundPreviewPlayer sound_player_;

    rpg::DialogueAsset* asset_ = nullptr;
    std::string current_node_id_;
    std::vector<std::string> node_ids_;
    std::vector<std::string> available_dialogues_;
    int selected_choice_row_ = -1;
    bool updating_ui_ = false;

    // Редактор выбранного узла
    QLineEdit* node_speaker_edit_ = nullptr;
    QComboBox* node_portrait_combo_ = nullptr;
    QLineEdit* node_sound_edit_ = nullptr;
    QPushButton* node_sound_play_btn_ = nullptr;
    QPushButton* node_sound_browse_btn_ = nullptr;
    QPushButton* node_on_enter_btn_ = nullptr;
    QPlainTextEdit* node_text_edit_ = nullptr;

    // Редактор вариантов ответа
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

    // Живое превью окна Quake II
    QLabel* q2_preview_label_ = nullptr;
    QLabel* q2_budget_label_ = nullptr;
};

} // namespace dequake::app
