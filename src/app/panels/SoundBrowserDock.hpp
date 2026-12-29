#pragma once

#include "SoundPreviewPlayer.hpp"
#include "panels/ResourceBrowserWidget.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <QComboBox>
#include <QDockWidget>
#include <QLabel>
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
    void workspaceResourceDeleted(const QString& id_or_folder,
                                  const QString& deleted_disk_path,
                                  bool is_folder);
    void statusMessageRequested(const QString& message, int timeout_ms = 4000);

private:
    void BuildUi();
    void PopulateList();
    std::string SelectedVirtualPath() const;
    void UpdateSelectionInfo();
    void PlayPath(const std::string& vpath);
    void PlaySelected();
    void CopyPathKey(const std::string& vpath);
    void CopySelectedPath();
    void CopyPathToMod(const std::string& vpath);
    void CopySelectedToMod();
    void EmitAssignDialogueFor(const std::string& vpath);
    void EmitAssignDialogue();
    void EmitAssignEntityFor(const std::string& vpath);
    void EmitAssignEntity();

    const vfs::VirtualFileSystem* vfs_ = nullptr;
    std::filesystem::path workspace_output_dir_;
    std::vector<vfs::FileEntry> all_sounds_;
    SoundPreviewPlayer player_;

    QComboBox* source_combo_ = nullptr;
    QComboBox* ext_combo_ = nullptr;
    ResourceBrowserWidget* sound_browser_ = nullptr;
    QLabel* details_label_ = nullptr;

    QPushButton* play_btn_ = nullptr;
    QPushButton* stop_btn_ = nullptr;
    QPushButton* copy_path_btn_ = nullptr;
    QPushButton* copy_mod_btn_ = nullptr;
    QPushButton* assign_dlg_btn_ = nullptr;
    QPushButton* assign_ent_btn_ = nullptr;
};

} // namespace dequake::app
