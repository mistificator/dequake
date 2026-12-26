#pragma once

#include "StudioSettings.hpp"
#include "packaging/ModPackager.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <filesystem>
#include <string>
#include <vector>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTabWidget>
#include <QTableWidget>

namespace dequake::app {

class ModPackagerDialog final : public QDialog {
    Q_OBJECT

public:
    ModPackagerDialog(
        const vfs::VirtualFileSystem* vfs,
        const std::filesystem::path& workspace_dir,
        const std::filesystem::path& config_path,
        StudioSettings& settings,
        QWidget* parent = nullptr);

    // Универсальный запуск Quake II с подключённым модом (+set game <mod> +map <map>)
    static bool LaunchGameExecutable(
        const std::filesystem::path& executable_path,
        const std::filesystem::path& engine_root,
        const std::string& mod_folder_name,
        const std::string& start_map,
        const std::string& extra_args,
        QString& out_error);

    // Возвращает актуальные пути DLL с учётом ручных оверрайдов в настройках
    static packaging::DetectedGameDlls ResolveEffectiveDlls(const StudioSettings& settings);

private:
    void BuildUi();
    void PopulateDetectedTargets();
    void ApplySettingsToUi();
    void SaveUiToSettings();
    packaging::DetectedGameDlls CurrentDllsFromUi() const;
    void RefreshDllStatusLabels();

    void OnTargetPresetChanged(int combo_index);
    void OnRescanDlls();
    void OnRunAudit();
    bool RunInstallOrUpdate(bool launch_after);
    void OnLaunchGameOnly();
    void OnOpenInstalledModFolder();
    void OnPackageRelease();

    const vfs::VirtualFileSystem* vfs_ = nullptr;
    std::filesystem::path workspace_dir_;
    std::filesystem::path config_path_;
    StudioSettings& settings_;

    std::vector<packaging::GameInstallTarget> detected_targets_;

    // Общие параметры мода и DLL
    QLineEdit* workspace_edit_ = nullptr;
    QLineEdit* mod_folder_edit_ = nullptr;
    QLineEdit* start_map_edit_ = nullptr;

    QLineEdit* rerelease_dll_edit_ = nullptr;
    QLabel* rerelease_dll_status_ = nullptr;
    QLineEdit* classic_dll_edit_ = nullptr;
    QLabel* classic_dll_status_ = nullptr;

    QTabWidget* tabs_ = nullptr;

    // Вкладка 1: Install / Update & Launch
    QComboBox* target_preset_combo_ = nullptr;
    QComboBox* engine_type_combo_ = nullptr;
    QLineEdit* engine_root_edit_ = nullptr;
    QLineEdit* executable_edit_ = nullptr;
    QLineEdit* extra_args_edit_ = nullptr;
    QCheckBox* install_dll_check_ = nullptr;
    QCheckBox* clean_obsolete_check_ = nullptr;
    QCheckBox* create_bat_check_ = nullptr;
    QPushButton* install_btn_ = nullptr;
    QPushButton* install_launch_btn_ = nullptr;
    QPushButton* launch_only_btn_ = nullptr;
    QPushButton* open_mod_dir_btn_ = nullptr;
    QPlainTextEdit* install_log_ = nullptr;

    // Вкладка 2: Release Package (.zip / Folder)
    QLineEdit* mod_title_edit_ = nullptr;
    QLineEdit* mod_version_edit_ = nullptr;
    QCheckBox* pkg_remaster_dll_check_ = nullptr;
    QCheckBox* pkg_classic_dll_check_ = nullptr;
    QCheckBox* pkg_bat_check_ = nullptr;
    QCheckBox* export_zip_check_ = nullptr;
    QLineEdit* zip_path_edit_ = nullptr;
    QCheckBox* export_folder_check_ = nullptr;
    QLineEdit* release_dir_edit_ = nullptr;
    QPushButton* build_pkg_btn_ = nullptr;
    QPlainTextEdit* package_log_ = nullptr;

    // Вкладка 3: Integrity Audit
    QLabel* audit_summary_label_ = nullptr;
    QTableWidget* audit_table_ = nullptr;
};

} // namespace dequake::app