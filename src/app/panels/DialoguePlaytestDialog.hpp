#pragma once

#include "SoundPreviewPlayer.hpp"
#include "rpg/DialogueEngine.hpp"
#include "rpg/RpgStateStore.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <string>

#include <QCheckBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace dequake::app {

class DialoguePlaytestDialog final : public QDialog {
    Q_OBJECT

public:
    DialoguePlaytestDialog(
        rpg::DialogueAsset asset,
        const vfs::VirtualFileSystem* vfs,
        rpg::RpgStateStore initial_state = {},
        QWidget* parent = nullptr);
    ~DialoguePlaytestDialog() override;

private:
    void BuildUi();
    void StartSession(bool reset_state);
    void RefreshView();
    void RefreshStateInspector();
    void LogEffects(const rpg::DialogueExecutionEffects& eff);
    void OnPickChoice(int visible_idx);
    void OnAddQuickFlag();
    void OnAddQuickVar();

    rpg::DialogueAsset asset_;
    rpg::RpgStateStore initial_state_;
    rpg::RpgStateStore state_;
    rpg::DialogueSession session_;
    const vfs::VirtualFileSystem* vfs_ = nullptr;
    SoundPreviewPlayer sound_player_;

    QLabel* node_badge_label_ = nullptr;
    QLabel* speaker_label_ = nullptr;
    QLabel* dialogue_text_label_ = nullptr;
    QWidget* choices_container_ = nullptr;
    QVBoxLayout* choices_layout_ = nullptr;
    QCheckBox* show_locked_check_ = nullptr;
    QCheckBox* auto_sound_check_ = nullptr;

    QPlainTextEdit* effects_log_ = nullptr;
    QPlainTextEdit* state_view_ = nullptr;
    QLineEdit* quick_flag_edit_ = nullptr;
    QLineEdit* quick_var_edit_ = nullptr;
};

} // namespace dequake::app