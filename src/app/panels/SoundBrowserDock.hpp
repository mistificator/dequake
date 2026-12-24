#pragma once

#include "SoundPreviewPlayer.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <QComboBox>
#include <QDockWidget>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>

namespace dequake::app {

class SoundBrowserDock final : public QDockWidget {
    Q_OBJECT

public:
    explicit SoundBrowserDock(QWidget* parent = nullptr);
    ~SoundBrowserDock() override;

    void SetVfs(const vfs::VirtualFileSystem* vfs, std::filesystem::path workspace_output_dir = {});
    void RefreshCatalog();
    void StopPlayback();

    // Преобразует VFS-путь ("rtcw/sound/vo/foo.wav" -> "vo/foo.wav") в относительный путь Quake II
    static std::string ToQuake2SoundKey(const vfs::VirtualFileSystem* vfs, std::string_view vpath);

signals:
    void assignToDialogueNodeRequested(const QString& q2_sound_path);
    void assignToSelectedEntityRequested(const QString& q2_sound_path);
    void statusMessageRequested(const QString& message, int timeout_ms = 4000);

private:
    void BuildUi();
    void PopulateList();
    std::string SelectedVirtualPath() const;
    void UpdateSelectionInfo();
    void PlaySelected();
    void CopySelectedPath();
    void CopySelectedToMod();
    void EmitAssignDialogue();
    void EmitAssignEntity();

    const vfs::VirtualFileSystem* vfs_ = nullptr;
    std::filesystem::path workspace_output_dir_;
    std::vector<vfs::FileEntry> all_sounds_;
    SoundPreviewPlayer player_;

    QComboBox* source_combo_ = nullptr;
    QComboBox* ext_combo_ = nullptr;
    QLineEdit* filter_edit_ = nullptr;
    QLabel* count_label_ = nullptr;
    QListWidget* sound_list_ = nullptr;
    QLabel* details_label_ = nullptr;

    QPushButton* play_btn_ = nullptr;
    QPushButton* stop_btn_ = nullptr;
    QPushButton* copy_path_btn_ = nullptr;
    QPushButton* copy_mod_btn_ = nullptr;
    QPushButton* assign_dlg_btn_ = nullptr;
    QPushButton* assign_ent_btn_ = nullptr;
};

} // namespace dequake::app