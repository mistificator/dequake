#pragma once

#include "config/ResourceConfig.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace dequake::packaging {

enum class GameEngineTarget : std::uint8_t {
    Remaster = 0, // Quake II Remastered (rerelease/<mod>/game_x64.dll)
    Classic       // Q2RTX / Q2PRO / Yamagi (<engine>/<mod>/gamex86_64.dll + game.dll)
};

struct DetectedGameDlls {
    std::filesystem::path rerelease_dll; // game_x64.dll
    std::filesystem::path classic_dll;   // gamex86_64.dll
    std::filesystem::path yamagi_dll;    // game.dll (если пусто — копируется из classic_dll)

    bool HasRemaster() const noexcept { return !rerelease_dll.empty(); }
    bool HasClassic() const noexcept { return !classic_dll.empty() || !yamagi_dll.empty(); }
};

struct GameInstallTarget {
    std::string label;                      // Например: "Quake II Remastered", "Q2RTX", "Yamagi Quake II"
    GameEngineTarget engine = GameEngineTarget::Remaster;
    std::filesystem::path engine_root;      // Каталог, где лежит baseq2/ и создаётся <mod_name>/
    std::filesystem::path executable_path;  // Найденный .exe для запуска (может быть пустым)
    std::string source_mount_id;            // ID маунта из resources.json
};

enum class AuditSeverity : std::uint8_t {
    Info = 0,
    Warning,
    Error
};

struct ModAuditIssue {
    AuditSeverity severity = AuditSeverity::Warning;
    std::string category;    // "Maps", "Dialogues", "Models", "Textures", "HUD", "DLL"
    std::string source_file; // Относительный путь в workspace
    std::string message;
};

struct ModAuditReport {
    std::vector<ModAuditIssue> issues;

    std::size_t total_files = 0;
    std::uint64_t total_bytes = 0;
    std::size_t map_patches = 0;
    std::size_t dialogue_files = 0;
    std::size_t baked_actors = 0;
    std::size_t portrait_files = 0;
    std::size_t texture_files = 0;
    std::size_t hud_files = 0;

    std::size_t ErrorCount() const noexcept;
    std::size_t WarningCount() const noexcept;
};

struct ModInstallOptions {
    std::filesystem::path workspace_dir;
    std::filesystem::path engine_root;
    std::string mod_folder_name = "dequake";
    GameEngineTarget engine = GameEngineTarget::Remaster;
    DetectedGameDlls dlls;

    bool install_dll = true;
    bool clean_obsolete_files = true; // Удаляет только устаревшие файлы из прошлого .dequake_deploy.json
    bool create_launch_script = true;
    std::string start_map = "base1";
    std::string extra_launch_args;
    std::filesystem::path executable_path;
};

struct ModInstallResult {
    bool success = false;
    bool in_place_workspace = false; // true, если workspace_dir == установленная папка мода
    std::filesystem::path installed_mod_dir;
    std::filesystem::path launch_script_path;

    std::size_t files_copied = 0;
    std::size_t files_skipped_unchanged = 0;
    std::size_t files_removed = 0;
    bool dll_updated = false;
    std::uint64_t bytes_copied = 0;

    std::vector<std::string> warnings;
    std::string error_message;
};

struct ModPackageOptions {
    std::filesystem::path workspace_dir;
    std::string mod_folder_name = "dequake";
    std::string mod_title = "Dequake Mod";
    std::string mod_version = "0.1.0";
    std::string start_map = "base1";
    DetectedGameDlls dlls;

    bool include_remaster_dll = true;
    bool include_classic_dll = true;
    bool include_launch_scripts = true;

    bool export_zip = true;
    std::filesystem::path output_zip_path;

    bool export_folder = false;
    std::filesystem::path output_folder_dir;
};

struct ModPackageResult {
    bool success = false;
    std::filesystem::path zip_path;
    std::filesystem::path folder_path;

    std::size_t files_packed = 0;
    std::uint64_t uncompressed_bytes = 0;
    std::uint64_t zip_bytes = 0;

    std::vector<std::string> warnings;
    std::string error_message;
};

class ModPackager {
public:
    static std::string SanitizeModFolderName(std::string_view raw);

    // Ищет собранные game_x64.dll / gamex86_64.dll / game.dll рядом с бинарником и в дереве сборки
    static DetectedGameDlls DiscoverGameDlls(const std::filesystem::path& app_dir);

    // Автоматически извлекает пути установленных Quake II из mounts в ResourceConfig
    static std::vector<GameInstallTarget> DetectGameInstallTargets(const config::ResourceConfig& cfg);

    // Проверяет целостность рабочего каталога мода (JSON, ссылки на диалоги, портреты, звуки, модели)
    static ModAuditReport AuditWorkspace(
        const std::filesystem::path& workspace_dir,
        const vfs::VirtualFileSystem* vfs = nullptr,
        const DetectedGameDlls* dlls = nullptr);

    // Инкрементальная установка/обновление мода прямо в папку движка Quake II
    static ModInstallResult InstallOrUpdateMod(const ModInstallOptions& options);

    // Упаковка автономного релиза в .zip (через miniz) и/или чистую папку с .bat-скриптами
    static ModPackageResult PackageRelease(const ModPackageOptions& options);
};

} // namespace dequake::packaging