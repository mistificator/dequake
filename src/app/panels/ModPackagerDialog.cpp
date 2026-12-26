#include "panels/ModPackagerDialog.hpp"
#include "config/ResourceConfig.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>

#include <QAbstractItemView>
#include <QApplication>
#include <QBrush>
#include <QColor>
#include <QDesktopServices>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMessageBox>
#include <QProcess>
#include <QSignalBlocker>
#include <QUrl>
#include <QVBoxLayout>

namespace dequake::app {

namespace {

QString PathToQString(const std::filesystem::path& p) {
    return QString::fromStdU16String(p.u16string());
}

std::filesystem::path QStringToPath(const QString& s) {
    const QString trimmed = s.trimmed();
    return trimmed.isEmpty() ? std::filesystem::path{} : std::filesystem::path(trimmed.toStdU16String());
}

std::filesystem::path Utf8ToPath(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

QString FormatBytes(std::uint64_t bytes) {
    if (bytes >= 1024ULL * 1024ULL) {
        return QString("%1 MB").arg(static_cast<double>(bytes) / (1024.0 * 1024.0), 0, 'f', 2);
    }
    if (bytes >= 1024ULL) {
        return QString("%1 KB").arg(static_cast<double>(bytes) / 1024.0, 0, 'f', 1);
    }
    return QString("%1 B").arg(bytes);
}

const char* SeverityLabel(packaging::AuditSeverity sev) noexcept {
    switch (sev) {
        case packaging::AuditSeverity::Error:   return "ERROR";
        case packaging::AuditSeverity::Warning: return "WARN";
        case packaging::AuditSeverity::Info:
        default:                                return "INFO";
    }
}

QColor SeverityColor(packaging::AuditSeverity sev) {
    switch (sev) {
        case packaging::AuditSeverity::Error:   return QColor(245, 95, 95);
        case packaging::AuditSeverity::Warning: return QColor(255, 190, 75);
        case packaging::AuditSeverity::Info:
        default:                                return QColor(125, 195, 250);
    }
}

} // namespace

ModPackagerDialog::ModPackagerDialog(
    const vfs::VirtualFileSystem* vfs,
    const std::filesystem::path& workspace_dir,
    const std::filesystem::path& config_path,
    StudioSettings& settings,
    QWidget* parent)
    : QDialog(parent)
    , vfs_(vfs)
    , workspace_dir_(workspace_dir)
    , config_path_(config_path)
    , settings_(settings) {
    setWindowTitle("Mod Packager & Installer — Dequake Studio");
    resize(860, 660);

    BuildUi();
    PopulateDetectedTargets();
    ApplySettingsToUi();
    RefreshDllStatusLabels();
    OnRunAudit();
}

packaging::DetectedGameDlls ModPackagerDialog::ResolveEffectiveDlls(const StudioSettings& settings) {
    const std::filesystem::path app_dir = QStringToPath(QApplication::applicationDirPath());
    auto dlls = packaging::ModPackager::DiscoverGameDlls(app_dir);

    if (!settings.mod_rerelease_dll_override.empty()) {
        const auto p = Utf8ToPath(settings.mod_rerelease_dll_override);
        if (util::IsExistingRegularFile(p)) {
            dlls.rerelease_dll = p;
        }
    }
    if (!settings.mod_classic_dll_override.empty()) {
        const auto p = Utf8ToPath(settings.mod_classic_dll_override);
        if (util::IsExistingRegularFile(p)) {
            dlls.classic_dll = p;
            const auto sibling_yamagi = p.parent_path() / "game.dll";
            dlls.yamagi_dll = util::IsExistingRegularFile(sibling_yamagi) ? sibling_yamagi : p;
        }
    }
    return dlls;
}

bool ModPackagerDialog::LaunchGameExecutable(
    const std::filesystem::path& executable_path,
    const std::filesystem::path& engine_root,
    const std::string& mod_folder_name,
    const std::string& start_map,
    const std::string& extra_args,
    QString& out_error) {
    if (executable_path.empty() || !util::IsExistingRegularFile(executable_path)) {
        out_error = "Game executable not found. Specify the path to quake2ex_steam.exe / q2rtx.exe / yquake2.exe.";
        return false;
    }

    const std::string mod_name = packaging::ModPackager::SanitizeModFolderName(mod_folder_name);

    QStringList args;
    args << "+set" << "game" << QString::fromStdString(mod_name);
    if (!util::TrimAscii(start_map).empty()) {
        args << "+map" << QString::fromStdString(std::string(util::TrimAscii(start_map)));
    }
    if (!util::TrimAscii(extra_args).empty()) {
        args << QProcess::splitCommand(QString::fromStdString(extra_args));
    }

    const std::filesystem::path work_dir = executable_path.has_parent_path()
        ? executable_path.parent_path()
        : engine_root;

    const bool started = QProcess::startDetached(
        PathToQString(executable_path),
        args,
        PathToQString(work_dir));
    if (!started) {
        out_error = "Failed to start process: " + PathToQString(executable_path);
        return false;
    }
    return true;
}

void ModPackagerDialog::BuildUi() {
    auto* root = new QVBoxLayout(this);
    root->setSpacing(8);

    // --- Верхняя секция: Workspace + Mod ID + DLL ---
    auto* top_group = new QGroupBox("Mod Source & Game DLLs", this);
    auto* top_form = new QFormLayout(top_group);
    top_form->setSpacing(5);

    auto* ws_row = new QHBoxLayout();
    workspace_edit_ = new QLineEdit(PathToQString(workspace_dir_), top_group);
    workspace_edit_->setReadOnly(true);
    auto* open_ws_btn = new QPushButton("Open...", top_group);
    open_ws_btn->setFixedWidth(72);
    ws_row->addWidget(workspace_edit_, 1);
    ws_row->addWidget(open_ws_btn);
    top_form->addRow("Workspace:", ws_row);

    auto* id_row = new QHBoxLayout();
    mod_folder_edit_ = new QLineEdit(top_group);
    mod_folder_edit_->setPlaceholderText("dequake");
    mod_folder_edit_->setToolTip("Mod directory name next to baseq2/ (used in +set game <name>)");
    id_row->addWidget(mod_folder_edit_, 1);
    id_row->addWidget(new QLabel("Start map:", top_group));
    start_map_edit_ = new QLineEdit(top_group);
    start_map_edit_->setPlaceholderText("base1");
    start_map_edit_->setFixedWidth(130);
    id_row->addWidget(start_map_edit_);
    top_form->addRow("Mod Folder:", id_row);

    auto* rem_dll_row = new QHBoxLayout();
    rerelease_dll_edit_ = new QLineEdit(top_group);
    rerelease_dll_edit_->setPlaceholderText("Auto-detected game_x64.dll (Quake II Remastered)");
    auto* rem_dll_btn = new QPushButton("...", top_group);
    rem_dll_btn->setFixedWidth(30);
    rerelease_dll_status_ = new QLabel(top_group);
    rerelease_dll_status_->setMinimumWidth(68);
    rem_dll_row->addWidget(rerelease_dll_edit_, 1);
    rem_dll_row->addWidget(rem_dll_btn);
    rem_dll_row->addWidget(rerelease_dll_status_);
    top_form->addRow("Remaster DLL:", rem_dll_row);

    auto* cls_dll_row = new QHBoxLayout();
    classic_dll_edit_ = new QLineEdit(top_group);
    classic_dll_edit_->setPlaceholderText("Auto-detected gamex86_64.dll (Q2RTX / Q2PRO / Yamagi)");
    auto* cls_dll_btn = new QPushButton("...", top_group);
    cls_dll_btn->setFixedWidth(30);
    classic_dll_status_ = new QLabel(top_group);
    classic_dll_status_->setMinimumWidth(68);
    auto* rescan_dll_btn = new QPushButton("Rescan", top_group);
    rescan_dll_btn->setFixedWidth(68);
    cls_dll_row->addWidget(classic_dll_edit_, 1);
    cls_dll_row->addWidget(cls_dll_btn);
    cls_dll_row->addWidget(classic_dll_status_);
    cls_dll_row->addWidget(rescan_dll_btn);
    top_form->addRow("Classic DLL:", cls_dll_row);

    root->addWidget(top_group);

    // --- Вкладки ---
    tabs_ = new QTabWidget(this);
    root->addWidget(tabs_, 1);

    // === Вкладка 1: Install / Update & Launch ===
    auto* install_tab = new QWidget(tabs_);
    auto* install_layout = new QVBoxLayout(install_tab);
    install_layout->setSpacing(8);

    auto* target_form = new QFormLayout();
    target_form->setSpacing(5);

    target_preset_combo_ = new QComboBox(install_tab);
    target_form->addRow("Detected Game:", target_preset_combo_);

    engine_type_combo_ = new QComboBox(install_tab);
    engine_type_combo_->addItem("Quake II Remastered (game_x64.dll)", static_cast<int>(packaging::GameEngineTarget::Remaster));
    engine_type_combo_->addItem("Q2RTX / Q2PRO / Yamagi (gamex86_64.dll + game.dll)", static_cast<int>(packaging::GameEngineTarget::Classic));
    target_form->addRow("Engine Target:", engine_type_combo_);

    auto* root_row = new QHBoxLayout();
    engine_root_edit_ = new QLineEdit(install_tab);
    engine_root_edit_->setPlaceholderText("Directory containing baseq2/ (e.g. C:/Games/Quake II/rerelease)");
    auto* root_browse_btn = new QPushButton("Browse...", install_tab);
    root_row->addWidget(engine_root_edit_, 1);
    root_row->addWidget(root_browse_btn);
    target_form->addRow("Game Root Dir:", root_row);

    auto* exe_row = new QHBoxLayout();
    executable_edit_ = new QLineEdit(install_tab);
    executable_edit_->setPlaceholderText("Optional: path to quake2ex_steam.exe / q2rtx.exe / yquake2.exe");
    auto* exe_browse_btn = new QPushButton("Browse...", install_tab);
    exe_row->addWidget(executable_edit_, 1);
    exe_row->addWidget(exe_browse_btn);
    target_form->addRow("Executable:", exe_row);

    extra_args_edit_ = new QLineEdit(install_tab);
    extra_args_edit_->setPlaceholderText("Optional extra args (e.g. +set dequake_hud strogg +set developer 1)");
    target_form->addRow("Launch Args:", extra_args_edit_);
    install_layout->addLayout(target_form);

    auto* opt_row = new QHBoxLayout();
    install_dll_check_ = new QCheckBox("Install / update DLL", install_tab);
    install_dll_check_->setChecked(true);
    clean_obsolete_check_ = new QCheckBox("Clean obsolete files (safe, keeps save/)", install_tab);
    clean_obsolete_check_->setChecked(true);
    create_bat_check_ = new QCheckBox("Generate play_<mod>.bat", install_tab);
    create_bat_check_->setChecked(true);
    opt_row->addWidget(install_dll_check_);
    opt_row->addWidget(clean_obsolete_check_);
    opt_row->addWidget(create_bat_check_);
    opt_row->addStretch(1);
    install_layout->addLayout(opt_row);

    auto* act_row = new QHBoxLayout();
    install_btn_ = new QPushButton("Install / Update Mod", install_tab);
    install_btn_->setMinimumHeight(32);
    install_launch_btn_ = new QPushButton("Install & Launch Game", install_tab);
    install_launch_btn_->setMinimumHeight(32);
    launch_only_btn_ = new QPushButton("Launch Game", install_tab);
    launch_only_btn_->setMinimumHeight(32);
    open_mod_dir_btn_ = new QPushButton("Open Mod Folder", install_tab);
    open_mod_dir_btn_->setMinimumHeight(32);
    act_row->addWidget(install_btn_, 2);
    act_row->addWidget(install_launch_btn_, 2);
    act_row->addWidget(launch_only_btn_, 1);
    act_row->addWidget(open_mod_dir_btn_, 1);
    install_layout->addLayout(act_row);

    install_log_ = new QPlainTextEdit(install_tab);
    install_log_->setReadOnly(true);
    install_log_->setPlaceholderText(
        "Click 'Install / Update Mod' to copy changed mod files & DLL directly into your Quake II folder.\n"
        "Unchanged files are skipped automatically; save/ and config.cfg are never touched.");
    install_layout->addWidget(install_log_, 1);

    tabs_->addTab(install_tab, "Install / Update & Launch");

    // === Вкладка 2: Release Package (.zip / Folder) ===
    auto* pkg_tab = new QWidget(tabs_);
    auto* pkg_layout = new QVBoxLayout(pkg_tab);
    pkg_layout->setSpacing(8);

    auto* meta_form = new QFormLayout();
    meta_form->setSpacing(5);

    auto* tv_row = new QHBoxLayout();
    mod_title_edit_ = new QLineEdit(pkg_tab);
    mod_title_edit_->setPlaceholderText("Dequake Mod");
    tv_row->addWidget(mod_title_edit_, 1);
    tv_row->addWidget(new QLabel("Version:", pkg_tab));
    mod_version_edit_ = new QLineEdit(pkg_tab);
    mod_version_edit_->setPlaceholderText("0.1.0");
    mod_version_edit_->setFixedWidth(100);
    tv_row->addWidget(mod_version_edit_);
    meta_form->addRow("Mod Title:", tv_row);

    auto* pkg_dll_row = new QHBoxLayout();
    pkg_remaster_dll_check_ = new QCheckBox("Include Remaster game_x64.dll", pkg_tab);
    pkg_remaster_dll_check_->setChecked(true);
    pkg_classic_dll_check_ = new QCheckBox("Include Classic gamex86_64.dll + game.dll", pkg_tab);
    pkg_classic_dll_check_->setChecked(true);
    pkg_bat_check_ = new QCheckBox("Include .bat launchers", pkg_tab);
    pkg_bat_check_->setChecked(true);
    pkg_dll_row->addWidget(pkg_remaster_dll_check_);
    pkg_dll_row->addWidget(pkg_classic_dll_check_);
    pkg_dll_row->addWidget(pkg_bat_check_);
    pkg_dll_row->addStretch(1);
    meta_form->addRow("Bundle:", pkg_dll_row);

    auto* zip_row = new QHBoxLayout();
    export_zip_check_ = new QCheckBox("Export .zip:", pkg_tab);
    export_zip_check_->setChecked(true);
    zip_path_edit_ = new QLineEdit(pkg_tab);
    auto* zip_browse_btn = new QPushButton("Browse...", pkg_tab);
    zip_row->addWidget(export_zip_check_);
    zip_row->addWidget(zip_path_edit_, 1);
    zip_row->addWidget(zip_browse_btn);
    meta_form->addRow(zip_row);

    auto* dir_row = new QHBoxLayout();
    export_folder_check_ = new QCheckBox("Export Folder:", pkg_tab);
    export_folder_check_->setChecked(false);
    release_dir_edit_ = new QLineEdit(pkg_tab);
    auto* dir_browse_btn = new QPushButton("Browse...", pkg_tab);
    dir_row->addWidget(export_folder_check_);
    dir_row->addWidget(release_dir_edit_, 1);
    dir_row->addWidget(dir_browse_btn);
    meta_form->addRow(dir_row);
    pkg_layout->addLayout(meta_form);

    build_pkg_btn_ = new QPushButton("Build Release Package", pkg_tab);
    build_pkg_btn_->setMinimumHeight(32);
    pkg_layout->addWidget(build_pkg_btn_);

    package_log_ = new QPlainTextEdit(pkg_tab);
    package_log_->setReadOnly(true);
    package_log_->setPlaceholderText(
        "Creates a standalone distributable .zip archive (via miniz) and/or clean release folder "
        "with README_INSTALL.txt, mod_info.json and .bat launchers.");
    pkg_layout->addWidget(package_log_, 1);

    tabs_->addTab(pkg_tab, "Release Package (.zip / Folder)");

    // === Вкладка 3: Integrity Audit ===
    auto* audit_tab = new QWidget(tabs_);
    auto* audit_layout = new QVBoxLayout(audit_tab);
    audit_layout->setSpacing(6);

    auto* audit_top = new QHBoxLayout();
    audit_summary_label_ = new QLabel("Running audit...", audit_tab);
    audit_summary_label_->setWordWrap(true);
    auto* rerun_audit_btn = new QPushButton("Re-run Audit", audit_tab);
    audit_top->addWidget(audit_summary_label_, 1);
    audit_top->addWidget(rerun_audit_btn);
    audit_layout->addLayout(audit_top);

    audit_table_ = new QTableWidget(0, 4, audit_tab);
    audit_table_->setHorizontalHeaderLabels({ "Severity", "Category", "Source File", "Message" });
    audit_table_->verticalHeader()->setVisible(false);
    audit_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    audit_table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    audit_table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    audit_table_->horizontalHeader()->setStretchLastSection(true);
    audit_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    audit_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    audit_table_->setAlternatingRowColors(true);
    audit_layout->addWidget(audit_table_, 1);

    tabs_->addTab(audit_tab, "Integrity Audit");

    // --- Нижняя кнопка закрытия ---
    auto* footer = new QHBoxLayout();
    footer->addStretch(1);
    auto* close_btn = new QPushButton("Close", this);
    close_btn->setMinimumWidth(96);
    footer->addWidget(close_btn);
    root->addLayout(footer);

    // --- Сигналы ---
    connect(open_ws_btn, &QPushButton::clicked, this, [this]() {
        if (!workspace_dir_.empty()) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(PathToQString(workspace_dir_)));
        }
    });
    connect(rem_dll_btn, &QPushButton::clicked, this, [this]() {
        const QString p = QFileDialog::getOpenFileName(
            this, "Select Quake II Remastered game_x64.dll",
            rerelease_dll_edit_->text(), "DLL Files (*.dll)");
        if (!p.isEmpty()) {
            rerelease_dll_edit_->setText(p);
            RefreshDllStatusLabels();
        }
    });
    connect(cls_dll_btn, &QPushButton::clicked, this, [this]() {
        const QString p = QFileDialog::getOpenFileName(
            this, "Select Classic Quake II gamex86_64.dll",
            classic_dll_edit_->text(), "DLL Files (*.dll)");
        if (!p.isEmpty()) {
            classic_dll_edit_->setText(p);
            RefreshDllStatusLabels();
        }
    });
    connect(rerelease_dll_edit_, &QLineEdit::editingFinished, this, &ModPackagerDialog::RefreshDllStatusLabels);
    connect(classic_dll_edit_, &QLineEdit::editingFinished, this, &ModPackagerDialog::RefreshDllStatusLabels);
    connect(rescan_dll_btn, &QPushButton::clicked, this, &ModPackagerDialog::OnRescanDlls);

    connect(target_preset_combo_, &QComboBox::currentIndexChanged,
            this, &ModPackagerDialog::OnTargetPresetChanged);
    connect(root_browse_btn, &QPushButton::clicked, this, [this]() {
        const QString dir = QFileDialog::getExistingDirectory(
            this, "Select Quake II Directory (containing baseq2/)", engine_root_edit_->text());
        if (!dir.isEmpty()) {
            engine_root_edit_->setText(dir);
        }
    });
    connect(exe_browse_btn, &QPushButton::clicked, this, [this]() {
        const QString exe = QFileDialog::getOpenFileName(
            this, "Select Quake II Executable",
            executable_edit_->text().isEmpty() ? engine_root_edit_->text() : executable_edit_->text(),
            "Executables (*.exe);;All Files (*.*)");
        if (!exe.isEmpty()) {
            executable_edit_->setText(exe);
        }
    });

    connect(install_btn_, &QPushButton::clicked, this, [this]() { RunInstallOrUpdate(false); });
    connect(install_launch_btn_, &QPushButton::clicked, this, [this]() { RunInstallOrUpdate(true); });
    connect(launch_only_btn_, &QPushButton::clicked, this, &ModPackagerDialog::OnLaunchGameOnly);
    connect(open_mod_dir_btn_, &QPushButton::clicked, this, &ModPackagerDialog::OnOpenInstalledModFolder);

    connect(zip_browse_btn, &QPushButton::clicked, this, [this]() {
        const QString out = QFileDialog::getSaveFileName(
            this, "Select Output .zip Path", zip_path_edit_->text(), "ZIP Archives (*.zip)");
        if (!out.isEmpty()) {
            zip_path_edit_->setText(out);
        }
    });
    connect(dir_browse_btn, &QPushButton::clicked, this, [this]() {
        const QString dir = QFileDialog::getExistingDirectory(
            this, "Select Release Output Folder", release_dir_edit_->text());
        if (!dir.isEmpty()) {
            release_dir_edit_->setText(dir);
        }
    });
    connect(build_pkg_btn_, &QPushButton::clicked, this, &ModPackagerDialog::OnPackageRelease);
    connect(rerun_audit_btn, &QPushButton::clicked, this, &ModPackagerDialog::OnRunAudit);
    connect(close_btn, &QPushButton::clicked, this, [this]() {
        SaveUiToSettings();
        accept();
    });
}

void ModPackagerDialog::PopulateDetectedTargets() {
    detected_targets_.clear();
    if (!config_path_.empty() && util::IsExistingRegularFile(config_path_)) {
        try {
            const auto cfg = config::ResourceConfig::LoadFromFile(config_path_);
            detected_targets_ = packaging::ModPackager::DetectGameInstallTargets(cfg);
        } catch (...) {}
    }

    QSignalBlocker b(target_preset_combo_);
    target_preset_combo_->clear();
    for (std::size_t i = 0; i < detected_targets_.size(); ++i) {
        const auto& t = detected_targets_[i];
        target_preset_combo_->addItem(
            QString("%1  —  %2").arg(QString::fromStdString(t.label), PathToQString(t.engine_root)),
            static_cast<int>(i));
    }
    target_preset_combo_->addItem("Custom directory...", -1);
}

void ModPackagerDialog::ApplySettingsToUi() {
    mod_folder_edit_->setText(QString::fromStdString(
        settings_.mod_folder_name.empty() ? "dequake" : settings_.mod_folder_name));
    start_map_edit_->setText(QString::fromStdString(
        settings_.mod_start_map.empty() ? "base1" : settings_.mod_start_map));

    const auto dlls = ResolveEffectiveDlls(settings_);
    rerelease_dll_edit_->setText(PathToQString(dlls.rerelease_dll));
    classic_dll_edit_->setText(PathToQString(dlls.classic_dll));

    if (!settings_.mod_deploy_engine_root.empty()) {
        engine_root_edit_->setText(QString::fromStdString(settings_.mod_deploy_engine_root));
        executable_edit_->setText(QString::fromStdString(settings_.mod_deploy_executable));
        const int eng_idx = engine_type_combo_->findData(settings_.mod_deploy_engine_type);
        if (eng_idx >= 0) {
            engine_type_combo_->setCurrentIndex(eng_idx);
        }

        // Подсвечиваем совпавший авто-пресет, если путь совпадает
        const std::string saved_norm = util::NormalizeVirtualPath(settings_.mod_deploy_engine_root);
        int matched = target_preset_combo_->count() - 1;
        for (std::size_t i = 0; i < detected_targets_.size(); ++i) {
            if (util::NormalizeVirtualPath(util::PathToUtf8(detected_targets_[i].engine_root)) == saved_norm) {
                matched = static_cast<int>(i);
                break;
            }
        }
        QSignalBlocker b(target_preset_combo_);
        target_preset_combo_->setCurrentIndex(matched);
    } else if (!detected_targets_.empty()) {
        target_preset_combo_->setCurrentIndex(0);
        OnTargetPresetChanged(0);
    } else {
        target_preset_combo_->setCurrentIndex(target_preset_combo_->count() - 1);
    }

    extra_args_edit_->setText(QString::fromStdString(settings_.mod_deploy_extra_args));

    mod_title_edit_->setText(QString::fromStdString(
        settings_.mod_title.empty() ? "Dequake Mod" : settings_.mod_title));
    mod_version_edit_->setText(QString::fromStdString(
        settings_.mod_version.empty() ? "0.1.0" : settings_.mod_version));

    const std::string mod_slug = packaging::ModPackager::SanitizeModFolderName(
        mod_folder_edit_->text().toStdString());
    const std::filesystem::path default_dist = workspace_dir_.empty()
        ? (std::filesystem::current_path() / "dist")
        : (workspace_dir_.parent_path() / "dist");

    if (!settings_.mod_last_zip_path.empty()) {
        zip_path_edit_->setText(QString::fromStdString(settings_.mod_last_zip_path));
    } else {
        zip_path_edit_->setText(PathToQString(
            default_dist / (mod_slug + "_v" + mod_version_edit_->text().toStdString() + ".zip")));
    }

    if (!settings_.mod_last_release_dir.empty()) {
        release_dir_edit_->setText(QString::fromStdString(settings_.mod_last_release_dir));
    } else {
        release_dir_edit_->setText(PathToQString(default_dist / (mod_slug + "_release")));
    }
}

void ModPackagerDialog::SaveUiToSettings() {
    settings_.mod_folder_name = packaging::ModPackager::SanitizeModFolderName(
        mod_folder_edit_->text().toStdString());
    settings_.mod_start_map = start_map_edit_->text().trimmed().toStdString();
    settings_.mod_title = mod_title_edit_->text().trimmed().toStdString();
    settings_.mod_version = mod_version_edit_->text().trimmed().toStdString();
    settings_.mod_deploy_engine_root = util::PathToUtf8(QStringToPath(engine_root_edit_->text()));
    settings_.mod_deploy_executable = util::PathToUtf8(QStringToPath(executable_edit_->text()));
    settings_.mod_deploy_engine_type = engine_type_combo_->currentData().toInt();
    settings_.mod_deploy_extra_args = extra_args_edit_->text().trimmed().toStdString();
    settings_.mod_rerelease_dll_override = util::PathToUtf8(QStringToPath(rerelease_dll_edit_->text()));
    settings_.mod_classic_dll_override = util::PathToUtf8(QStringToPath(classic_dll_edit_->text()));
    settings_.mod_last_zip_path = util::PathToUtf8(QStringToPath(zip_path_edit_->text()));
    settings_.mod_last_release_dir = util::PathToUtf8(QStringToPath(release_dir_edit_->text()));
    settings_.Save();
}

packaging::DetectedGameDlls ModPackagerDialog::CurrentDllsFromUi() const {
    packaging::DetectedGameDlls dlls;
    dlls.rerelease_dll = QStringToPath(rerelease_dll_edit_->text());
    dlls.classic_dll = QStringToPath(classic_dll_edit_->text());
    if (!dlls.classic_dll.empty()) {
        const auto sib = dlls.classic_dll.parent_path() / "game.dll";
        dlls.yamagi_dll = util::IsExistingRegularFile(sib) ? sib : dlls.classic_dll;
    }
    return dlls;
}

void ModPackagerDialog::RefreshDllStatusLabels() {
    const auto dlls = CurrentDllsFromUi();
    const bool rem_ok = !dlls.rerelease_dll.empty() && util::IsExistingRegularFile(dlls.rerelease_dll);
    const bool cls_ok = !dlls.classic_dll.empty() && util::IsExistingRegularFile(dlls.classic_dll);

    rerelease_dll_status_->setText(
        rem_ok ? "<span style='color:#4ec970;'><b>Found</b></span>"
               : "<span style='color:#ffb84d;'><b>Missing</b></span>");
    classic_dll_status_->setText(
        cls_ok ? "<span style='color:#4ec970;'><b>Found</b></span>"
               : "<span style='color:#9aa4b2;'>Not built</span>");
}

void ModPackagerDialog::OnTargetPresetChanged(int combo_index) {
    const int idx = target_preset_combo_->itemData(combo_index).toInt();
    if (idx < 0 || static_cast<std::size_t>(idx) >= detected_targets_.size()) {
        return;
    }
    const auto& t = detected_targets_[static_cast<std::size_t>(idx)];
    engine_root_edit_->setText(PathToQString(t.engine_root));
    executable_edit_->setText(PathToQString(t.executable_path));
    const int e_idx = engine_type_combo_->findData(static_cast<int>(t.engine));
    if (e_idx >= 0) {
        engine_type_combo_->setCurrentIndex(e_idx);
    }
}

void ModPackagerDialog::OnRescanDlls() {
    const std::filesystem::path app_dir = QStringToPath(QApplication::applicationDirPath());
    const auto dlls = packaging::ModPackager::DiscoverGameDlls(app_dir);
    rerelease_dll_edit_->setText(PathToQString(dlls.rerelease_dll));
    classic_dll_edit_->setText(PathToQString(dlls.classic_dll));
    RefreshDllStatusLabels();
    OnRunAudit();
}

void ModPackagerDialog::OnRunAudit() {
    const auto dlls = CurrentDllsFromUi();
    const auto report = packaging::ModPackager::AuditWorkspace(workspace_dir_, vfs_, &dlls);

    const std::size_t err_cnt = report.ErrorCount();
    const std::size_t warn_cnt = report.WarningCount();

    QString health;
    if (err_cnt > 0) {
        health = QString("<span style='color:#f55f5f;'><b>%1 error(s)</b></span>, %2 warning(s)")
                     .arg(err_cnt).arg(warn_cnt);
    } else if (warn_cnt > 0) {
        health = QString("<span style='color:#ffb84d;'><b>0 errors</b>, %1 warning(s)</span>").arg(warn_cnt);
    } else {
        health = "<span style='color:#4ec970;'><b>ALL CHECKS PASSED</b></span>";
    }

    audit_summary_label_->setText(
        QString("Files: <b>%1</b> (%2) | Maps: %3 | Dialogues: %4 | Actors: %5 | Portraits: %6 | Textures: %7 | HUD: %8<br>"
                "Status: %9")
            .arg(report.total_files)
            .arg(FormatBytes(report.total_bytes))
            .arg(report.map_patches)
            .arg(report.dialogue_files)
            .arg(report.baked_actors)
            .arg(report.portrait_files)
            .arg(report.texture_files)
            .arg(report.hud_files)
            .arg(health));

    tabs_->setTabText(
        2,
        err_cnt > 0
            ? QString("Integrity Audit (%1!)").arg(err_cnt)
            : (warn_cnt > 0 ? QString("Integrity Audit (%1w)").arg(warn_cnt) : "Integrity Audit (OK)"));

    audit_table_->setRowCount(0);
    for (const auto& issue : report.issues) {
        const int row = audit_table_->rowCount();
        audit_table_->insertRow(row);

        auto* sev_item = new QTableWidgetItem(SeverityLabel(issue.severity));
        sev_item->setForeground(QBrush(SeverityColor(issue.severity)));
        audit_table_->setItem(row, 0, sev_item);
        audit_table_->setItem(row, 1, new QTableWidgetItem(QString::fromStdString(issue.category)));
        audit_table_->setItem(row, 2, new QTableWidgetItem(QString::fromStdString(issue.source_file)));
        audit_table_->setItem(row, 3, new QTableWidgetItem(QString::fromStdString(issue.message)));
    }
}

bool ModPackagerDialog::RunInstallOrUpdate(bool launch_after) {
    SaveUiToSettings();

    packaging::ModInstallOptions opts;
    opts.workspace_dir = workspace_dir_;
    opts.engine_root = QStringToPath(engine_root_edit_->text());
    opts.mod_folder_name = mod_folder_edit_->text().toStdString();
    opts.engine = static_cast<packaging::GameEngineTarget>(engine_type_combo_->currentData().toInt());
    opts.dlls = CurrentDllsFromUi();
    opts.install_dll = install_dll_check_->isChecked();
    opts.clean_obsolete_files = clean_obsolete_check_->isChecked();
    opts.create_launch_script = create_bat_check_->isChecked();
    opts.start_map = start_map_edit_->text().trimmed().toStdString();
    opts.extra_launch_args = extra_args_edit_->text().trimmed().toStdString();
    opts.executable_path = QStringToPath(executable_edit_->text());

    QApplication::setOverrideCursor(Qt::WaitCursor);
    const auto res = packaging::ModPackager::InstallOrUpdateMod(opts);
    QApplication::restoreOverrideCursor();

    install_log_->clear();
    if (!res.success) {
        install_log_->appendPlainText("[ERROR] " + QString::fromStdString(res.error_message));
        QMessageBox::critical(this, "Install / Update Failed", QString::fromStdString(res.error_message));
        return false;
    }

    install_log_->appendPlainText("Mod installed / updated successfully!");
    install_log_->appendPlainText("Target folder: " + PathToQString(res.installed_mod_dir));
    install_log_->appendPlainText(
        QString("Files copied: %1 | Unchanged skipped: %2 | Obsolete removed: %3 | Data written: %4")
            .arg(res.files_copied)
            .arg(res.files_skipped_unchanged)
            .arg(res.files_removed)
            .arg(FormatBytes(res.bytes_copied)));
    install_log_->appendPlainText(
        res.dll_updated ? "Game DLL: updated." : "Game DLL: already up to date (or skipped).");
    if (!res.launch_script_path.empty()) {
        install_log_->appendPlainText("Launch script: " + PathToQString(res.launch_script_path));
    }
    for (const auto& w : res.warnings) {
        install_log_->appendPlainText("[WARN] " + QString::fromStdString(w));
    }

    if (launch_after) {
        OnLaunchGameOnly();
    }
    return true;
}

void ModPackagerDialog::OnLaunchGameOnly() {
    SaveUiToSettings();
    QString err;
    if (!LaunchGameExecutable(
            QStringToPath(executable_edit_->text()),
            QStringToPath(engine_root_edit_->text()),
            mod_folder_edit_->text().toStdString(),
            start_map_edit_->text().trimmed().toStdString(),
            extra_args_edit_->text().trimmed().toStdString(),
            err)) {
        QMessageBox::warning(this, "Launch Failed", err);
    } else {
        install_log_->appendPlainText("Launched: " + executable_edit_->text().trimmed());
    }
}

void ModPackagerDialog::OnOpenInstalledModFolder() {
    const auto root = QStringToPath(engine_root_edit_->text());
    const std::string mod_name = packaging::ModPackager::SanitizeModFolderName(
        mod_folder_edit_->text().toStdString());
    const auto mod_dir = root / Utf8ToPath(mod_name);
    const auto to_open = std::filesystem::exists(mod_dir) ? mod_dir : root;
    if (!to_open.empty() && std::filesystem::exists(to_open)) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(PathToQString(to_open)));
    }
}

void ModPackagerDialog::OnPackageRelease() {
    SaveUiToSettings();

    packaging::ModPackageOptions opts;
    opts.workspace_dir = workspace_dir_;
    opts.mod_folder_name = mod_folder_edit_->text().toStdString();
    opts.mod_title = mod_title_edit_->text().trimmed().isEmpty()
        ? std::string("Dequake Mod")
        : mod_title_edit_->text().trimmed().toStdString();
    opts.mod_version = mod_version_edit_->text().trimmed().isEmpty()
        ? std::string("0.1.0")
        : mod_version_edit_->text().trimmed().toStdString();
    opts.start_map = start_map_edit_->text().trimmed().toStdString();
    opts.dlls = CurrentDllsFromUi();
    opts.include_remaster_dll = pkg_remaster_dll_check_->isChecked();
    opts.include_classic_dll = pkg_classic_dll_check_->isChecked();
    opts.include_launch_scripts = pkg_bat_check_->isChecked();
    opts.export_zip = export_zip_check_->isChecked();
    opts.output_zip_path = QStringToPath(zip_path_edit_->text());
    opts.export_folder = export_folder_check_->isChecked();
    opts.output_folder_dir = QStringToPath(release_dir_edit_->text());

    QApplication::setOverrideCursor(Qt::WaitCursor);
    const auto res = packaging::ModPackager::PackageRelease(opts);
    QApplication::restoreOverrideCursor();

    package_log_->clear();
    if (!res.success) {
        package_log_->appendPlainText("[ERROR] " + QString::fromStdString(res.error_message));
        QMessageBox::critical(this, "Package Release Failed", QString::fromStdString(res.error_message));
        return;
    }

    package_log_->appendPlainText("Release package created successfully!");
    package_log_->appendPlainText(
        QString("Files packed: %1 | Uncompressed: %2")
            .arg(res.files_packed)
            .arg(FormatBytes(res.uncompressed_bytes)));
    if (!res.zip_path.empty()) {
        package_log_->appendPlainText(
            QString("ZIP archive: %1 (%2)").arg(PathToQString(res.zip_path), FormatBytes(res.zip_bytes)));
    }
    if (!res.folder_path.empty()) {
        package_log_->appendPlainText("Release folder: " + PathToQString(res.folder_path));
    }
    for (const auto& w : res.warnings) {
        package_log_->appendPlainText("[WARN] " + QString::fromStdString(w));
    }

    QMessageBox box(this);
    box.setIcon(QMessageBox::Information);
    box.setWindowTitle("Release Package Complete");
    box.setText(QString("Packed %1 file(s) successfully.").arg(res.files_packed));
    QPushButton* open_btn = box.addButton("Open Output Folder", QMessageBox::ActionRole);
    box.addButton(QMessageBox::Ok);
    box.exec();

    if (box.clickedButton() == open_btn) {
        const auto dir = !res.zip_path.empty() ? res.zip_path.parent_path() : res.folder_path.parent_path();
        if (!dir.empty()) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(PathToQString(dir)));
        }
    }
}

} // namespace dequake::app