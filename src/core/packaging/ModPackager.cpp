#include "packaging/ModPackager.hpp"
#include "patches/PatchKeys.h"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>
#include <system_error>
#include <unordered_set>

#include <miniz.h>
#include <nlohmann/json.hpp>

namespace dequake::packaging {

namespace {

constexpr const char* kDeployManifestName = ".dequake_deploy.json";

std::filesystem::path Utf8ToPath(std::string_view utf8) {
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string PathToGenericUtf8(const std::filesystem::path& p) {
    const auto u8 = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

bool IsExistingDir(const std::filesystem::path& p) noexcept {
    std::error_code ec;
    return !p.empty() && std::filesystem::exists(p, ec) && std::filesystem::is_directory(p, ec);
}

bool ReadFileBytes(const std::filesystem::path& path, std::vector<std::byte>& out_bytes) {
    out_bytes.clear();
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in.is_open()) {
        return false;
    }
    const auto sz = in.tellg();
    if (sz < 0) {
        return false;
    }
    out_bytes.resize(static_cast<std::size_t>(sz));
    in.seekg(0, std::ios::beg);
    if (!out_bytes.empty()) {
        in.read(reinterpret_cast<char*>(out_bytes.data()), static_cast<std::streamsize>(out_bytes.size()));
        if (!in) {
            return false;
        }
    }
    return true;
}

std::optional<std::string> ReadFileText(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return std::nullopt;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool WriteTextFile(const std::filesystem::path& path, std::string_view text, std::string* out_err = nullptr) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        if (out_err) *out_err = "Failed to write file: " + util::PathToUtf8(path);
        return false;
    }
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!out.good()) {
        if (out_err) *out_err = "I/O error while writing: " + util::PathToUtf8(path);
        return false;
    }
    return true;
}

// Проверяет, следует ли пропустить служебный/разработческий файл при установке или упаковке мода
bool ShouldExcludeFromModPackage(std::string_view rel_norm) noexcept {
    if (rel_norm.empty()) {
        return true;
    }
    if (rel_norm == kDeployManifestName ||
        rel_norm.starts_with("recipes/") ||
        rel_norm.starts_with("save/") ||
        rel_norm.starts_with(".git/") ||
        rel_norm.ends_with(".dqrecipe.json") ||
        rel_norm.ends_with(".bak") ||
        rel_norm.ends_with(".tmp") ||
        rel_norm.ends_with(".orig") ||
        rel_norm.ends_with(".log") ||
        rel_norm.ends_with(".ent") ||
        rel_norm.ends_with(".dll") ||
        rel_norm.ends_with(".pdb") ||
        rel_norm.ends_with(".exp") ||
        rel_norm.ends_with(".lib") ||
        rel_norm.ends_with(".bat") ||
        rel_norm.ends_with(".sh") ||
        rel_norm.ends_with(".zip") ||
        rel_norm == "config.cfg" ||
        rel_norm == "autoexec.cfg" ||
        rel_norm == "q2config.cfg") {
        return true;
    }
    return false;
}

struct WorkspaceFile {
    std::filesystem::path disk_path;
    std::string rel_path; // Нормализованный относительный путь с '/'
    std::uint64_t size = 0;
};

std::vector<WorkspaceFile> CollectWorkspaceFiles(const std::filesystem::path& workspace_dir) {
    std::vector<WorkspaceFile> files;
    if (!IsExistingDir(workspace_dir)) {
        return files;
    }

    std::error_code ec;
    auto it = std::filesystem::recursive_directory_iterator(
        workspace_dir, std::filesystem::directory_options::skip_permission_denied, ec);

    for (const auto& entry : it) {
        if (!entry.is_regular_file(ec)) {
            continue;
        }
        const auto rel = std::filesystem::relative(entry.path(), workspace_dir, ec);
        if (ec) {
            continue;
        }
        const std::string rel_generic = PathToGenericUtf8(rel);
        const std::string rel_lower = util::NormalizeVirtualPath(rel_generic);
        if (ShouldExcludeFromModPackage(rel_lower)) {
            continue;
        }
        const auto sz = entry.file_size(ec);
        files.push_back(WorkspaceFile{
            entry.path(),
            rel_generic,
            ec ? 0ULL : static_cast<std::uint64_t>(sz)
        });
    }

    std::sort(files.begin(), files.end(), [](const WorkspaceFile& a, const WorkspaceFile& b) {
        return util::ToLowerAscii(a.rel_path) < util::ToLowerAscii(b.rel_path);
    });
    return files;
}

bool AreFilesSameSizeAndMtime(const std::filesystem::path& src, const std::filesystem::path& dst) noexcept {
    std::error_code ec1, ec2;
    if (!std::filesystem::exists(dst, ec1) || ec1) {
        return false;
    }
    const auto s_sz = std::filesystem::file_size(src, ec1);
    const auto d_sz = std::filesystem::file_size(dst, ec2);
    if (ec1 || ec2 || s_sz != d_sz) {
        return false;
    }
    const auto s_tm = std::filesystem::last_write_time(src, ec1);
    const auto d_tm = std::filesystem::last_write_time(dst, ec2);
    if (ec1 || ec2) {
        return false;
    }
    return d_tm >= s_tm;
}

bool CopyFileSmart(
    const std::filesystem::path& src,
    const std::filesystem::path& dst,
    bool force_overwrite,
    bool& out_copied,
    std::uint64_t& out_bytes,
    std::string& out_error) {
    out_copied = false;
    out_bytes = 0;

    if (!force_overwrite && AreFilesSameSizeAndMtime(src, dst)) {
        return true;
    }

    std::error_code ec;
    if (dst.has_parent_path()) {
        std::filesystem::create_directories(dst.parent_path(), ec);
        if (ec) {
            out_error = "Failed to create directory: " + util::PathToUtf8(dst.parent_path()) + " (" + ec.message() + ")";
            return false;
        }
    }

    std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        out_error = "Failed to copy '" + util::PathToUtf8(src.filename()) + "' -> '" +
                    util::PathToUtf8(dst) + "' (" + ec.message() + ")";
        return false;
    }

    const auto sz = std::filesystem::file_size(src, ec);
    out_copied = true;
    out_bytes = ec ? 0ULL : static_cast<std::uint64_t>(sz);
    return true;
}

bool ExistsInWorkspaceOrVfs(
    const std::filesystem::path& workspace_dir,
    const vfs::VirtualFileSystem* vfs,
    std::string_view rel_path) {
    const std::string norm = util::NormalizeVirtualPath(rel_path);
    if (norm.empty()) {
        return false;
    }
    if (!workspace_dir.empty() && util::IsExistingRegularFile(workspace_dir / Utf8ToPath(norm))) {
        return true;
    }
    if (vfs && vfs->Exists(norm)) {
        return true;
    }
    return false;
}

bool SoundExists(
    const std::filesystem::path& workspace_dir,
    const vfs::VirtualFileSystem* vfs,
    std::string_view raw_sound) {
    std::string norm = util::NormalizeVirtualPath(raw_sound);
    if (norm.empty()) {
        return true;
    }
    if (!norm.starts_with("sound/")) {
        norm = "sound/" + norm;
    }
    if (ExistsInWorkspaceOrVfs(workspace_dir, vfs, norm)) {
        return true;
    }
    // Проверяем альтернативные расширения (.wav / .ogg)
    if (!norm.ends_with(".wav") && !norm.ends_with(".ogg")) {
        return ExistsInWorkspaceOrVfs(workspace_dir, vfs, norm + ".wav") ||
               ExistsInWorkspaceOrVfs(workspace_dir, vfs, norm + ".ogg");
    }
    return false;
}

bool PortraitExists(
    const std::filesystem::path& workspace_dir,
    const vfs::VirtualFileSystem* vfs,
    std::string_view raw_portrait) {
    std::string norm = util::NormalizeVirtualPath(raw_portrait);
    if (norm.empty()) {
        return true;
    }
    if (!norm.starts_with("pics/")) {
        norm = "pics/" + norm;
    }
    if (ExistsInWorkspaceOrVfs(workspace_dir, vfs, norm)) {
        return true;
    }
    for (const char* ext : { ".png", ".pcx", ".tga" }) {
        if (ExistsInWorkspaceOrVfs(workspace_dir, vfs, norm + ext)) {
            return true;
        }
    }
    return false;
}

bool DialogueFileExists(
    const std::filesystem::path& workspace_dir,
    const vfs::VirtualFileSystem* vfs,
    std::string_view raw_id) {
    const std::string id = util::ToLowerTrimmed(raw_id);
    if (id.empty()) {
        return true;
    }
    return ExistsInWorkspaceOrVfs(workspace_dir, vfs, "dialogues/" + id + ".dlg.json") ||
           ExistsInWorkspaceOrVfs(workspace_dir, vfs, "dialogues/" + id + ".json");
}

bool CustomActorExists(
    const std::filesystem::path& workspace_dir,
    const vfs::VirtualFileSystem* vfs,
    std::string_view classname) {
    const std::string lower = util::ToLowerTrimmed(classname);
    const std::string_view prefix(DEQ_CLASS_ACTOR_PREFIX);
    if (!lower.starts_with(prefix) || lower.size() <= prefix.size()) {
        return true;
    }
    const std::string actor_id = lower.substr(prefix.size());
    // Либо запечённый пакет models/dequake/<id>/actor.dqmodel.json, либо модель игрока players/<id>/tris.md2
    return ExistsInWorkspaceOrVfs(workspace_dir, vfs, "models/dequake/" + actor_id + "/actor.dqmodel.json") ||
           ExistsInWorkspaceOrVfs(workspace_dir, vfs, "players/" + actor_id + "/tris.md2");
}

std::string BuildLaunchBatContent(
    const std::filesystem::path& exe_path,
    GameEngineTarget engine,
    const std::string& mod_folder,
    const std::string& start_map,
    const std::string& extra_args) {
    std::ostringstream ss;
    ss << "@echo off\r\n";
    ss << "setlocal\r\n";
    ss << "cd /d \"%~dp0\"\r\n";

    std::string exe_cmd;
    if (!exe_path.empty()) {
        exe_cmd = "\"" + util::PathToUtf8(exe_path) + "\"";
    } else if (engine == GameEngineTarget::Remaster) {
        exe_cmd = "if exist \"..\\quake2ex_steam.exe\" (\"..\\quake2ex_steam.exe\"";
    } else {
        exe_cmd = "q2rtx.exe";
    }

    std::string args = "+set game " + mod_folder;
    if (!start_map.empty()) {
        args += " +map " + start_map;
    }
    if (!util::TrimAscii(extra_args).empty()) {
        args += " " + std::string(util::TrimAscii(extra_args));
    }

    if (!exe_path.empty()) {
        ss << "start \"\" " << exe_cmd << " " << args << " %*\r\n";
    } else if (engine == GameEngineTarget::Remaster) {
        ss << "if exist \"quake2ex_steam.exe\" (\r\n"
           << "  start \"\" \"quake2ex_steam.exe\" " << args << " %*\r\n"
           << ") else if exist \"quake2ex.exe\" (\r\n"
           << "  start \"\" \"quake2ex.exe\" " << args << " %*\r\n"
           << ") else if exist \"..\\quake2ex_steam.exe\" (\r\n"
           << "  start \"\" \"..\\quake2ex_steam.exe\" " << args << " %*\r\n"
           << ") else if exist \"..\\quake2ex.exe\" (\r\n"
           << "  start \"\" \"..\\quake2ex.exe\" " << args << " %*\r\n"
           << ") else (\r\n"
           << "  echo Quake II Remastered executable not found!\r\n"
           << "  pause\r\n"
           << ")\r\n";
    } else {
        ss << "if exist \"q2rtx.exe\" (\r\n"
           << "  start \"\" \"q2rtx.exe\" " << args << " %*\r\n"
           << ") else if exist \"q2pro.exe\" (\r\n"
           << "  start \"\" \"q2pro.exe\" " << args << " %*\r\n"
           << ") else if exist \"yquake2.exe\" (\r\n"
           << "  start \"\" \"yquake2.exe\" " << args << " %*\r\n"
           << ") else if exist \"quake2.exe\" (\r\n"
           << "  start \"\" \"quake2.exe\" " << args << " %*\r\n"
           << ") else (\r\n"
           << "  echo Quake II Classic executable not found!\r\n"
           << "  pause\r\n"
           << ")\r\n";
    }
    return ss.str();
}

std::string BuildReadmeContent(const ModPackageOptions& opts, const std::string& mod_dir) {
    std::ostringstream ss;
    ss << opts.mod_title << " (v" << opts.mod_version << ")\r\n";
    ss << "Packaged by Dequake Studio\r\n";
    ss << "==================================================\r\n\r\n";
    ss << "INSTALLATION:\r\n";
    ss << "1. Copy the '" << mod_dir << "' folder next to your game's 'baseq2' directory:\r\n";
    if (opts.include_remaster_dll) {
        ss << "   - Quake II Remastered: <Quake II>\\rerelease\\" << mod_dir << "\\\r\n";
    }
    if (opts.include_classic_dll) {
        ss << "   - Q2RTX / Q2PRO / Yamagi: <Quake II>\\" << mod_dir << "\\\r\n";
    }
    ss << "\r\nLAUNCH:\r\n";
    ss << "   - Quake II Remastered:\r\n";
    ss << "       quake2ex_steam.exe +set game " << mod_dir;
    if (!opts.start_map.empty()) ss << " +map " << opts.start_map;
    ss << "\r\n";
    ss << "   - Q2RTX / Q2PRO / Yamagi:\r\n";
    ss << "       q2rtx.exe +set game " << mod_dir;
    if (!opts.start_map.empty()) ss << " +map " << opts.start_map;
    ss << "\r\n\r\n";
    ss << "IN-GAME CONTROLS:\r\n";
    ss << "   - F1       : Mission Computer / Squad / Quests / Hero Profile\r\n";
    ss << "   - E (talk) : Talk to NPCs / Revive downed companions\r\n";
    ss << "   - H        : Holster / draw weapon\r\n";
    return ss.str();
}

std::string BuildModInfoJson(const ModPackageOptions& opts, const std::string& mod_dir) {
    nlohmann::json j;
    j["schema_version"] = 1;
    j["mod_folder"] = mod_dir;
    j["title"] = opts.mod_title;
    j["version"] = opts.mod_version;
    j["start_map"] = opts.start_map;
    j["engines"] = {
        { "remaster", opts.include_remaster_dll && opts.dlls.HasRemaster() },
        { "classic",  opts.include_classic_dll && opts.dlls.HasClassic() }
    };
    return j.dump(2) + "\n";
}

bool AddBytesToZip(
    mz_zip_archive& zip,
    const std::string& entry_name,
    const void* data,
    std::size_t size,
    std::string& out_error) {
    if (!mz_zip_writer_add_mem(&zip, entry_name.c_str(), data, size, MZ_DEFAULT_COMPRESSION)) {
        out_error = "miniz failed to compress entry: " + entry_name;
        return false;
    }
    return true;
}

bool AddDiskFileToZip(
    mz_zip_archive& zip,
    const std::filesystem::path& disk_path,
    const std::string& entry_name,
    std::uint64_t& out_uncompressed,
    std::string& out_error) {
    std::vector<std::byte> bytes;
    if (!ReadFileBytes(disk_path, bytes)) {
        out_error = "Failed to read file for ZIP: " + util::PathToUtf8(disk_path);
        return false;
    }
    if (!AddBytesToZip(zip, entry_name, bytes.data(), bytes.size(), out_error)) {
        return false;
    }
    out_uncompressed += bytes.size();
    return true;
}

} // namespace

std::size_t ModAuditReport::ErrorCount() const noexcept {
    return static_cast<std::size_t>(std::count_if(issues.begin(), issues.end(), [](const ModAuditIssue& i) {
        return i.severity == AuditSeverity::Error;
    }));
}

std::size_t ModAuditReport::WarningCount() const noexcept {
    return static_cast<std::size_t>(std::count_if(issues.begin(), issues.end(), [](const ModAuditIssue& i) {
        return i.severity == AuditSeverity::Warning;
    }));
}

std::string ModPackager::SanitizeModFolderName(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    bool prev_us = false;
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c == '-') {
            out.push_back(static_cast<char>(std::tolower(c)));
            prev_us = false;
        } else if (!out.empty() && !prev_us) {
            out.push_back('_');
            prev_us = true;
        }
    }
    while (!out.empty() && (out.back() == '_' || out.back() == '-')) {
        out.pop_back();
    }
    if (out.empty() || out == "baseq2") {
        return "dequake";
    }
    return out;
}

DetectedGameDlls ModPackager::DiscoverGameDlls(const std::filesystem::path& app_dir) {
    DetectedGameDlls out;

    // Строим упорядоченный список корней поиска (папка exe и вверх до 5 уровней build-дерева)
    std::vector<std::filesystem::path> roots;
    if (!app_dir.empty()) {
        std::filesystem::path cur = app_dir;
        for (int depth = 0; depth < 6 && !cur.empty(); ++depth) {
            roots.push_back(cur);
            const auto parent = cur.parent_path();
            if (parent == cur) break;
            cur = parent;
        }
    }
    std::error_code ec;
    const auto cwd = std::filesystem::current_path(ec);
    if (!ec && !cwd.empty()) {
        roots.push_back(cwd);
        roots.push_back(cwd / "build" / "msvc2022-x64");
    }

    auto find_first = [&](const std::vector<std::filesystem::path>& rel_candidates) -> std::filesystem::path {
        for (const auto& rel : rel_candidates) {
            for (const auto& root : roots) {
                const auto cand = root / rel;
                if (util::IsExistingRegularFile(cand)) {
                    return cand;
                }
            }
        }
        return {};
    };

    // Приоритет: релизный бандл (q2_rerelease/) -> Release -> RelWithDebInfo -> Debug
    out.rerelease_dll = find_first({
        std::filesystem::path("q2_rerelease") / "game_x64.dll",
        std::filesystem::path("game_x64.dll"),
        std::filesystem::path("src") / "game_rerelease" / "Release" / "game_x64.dll",
        std::filesystem::path("game_rerelease") / "Release" / "game_x64.dll",
        std::filesystem::path("src") / "game_rerelease" / "RelWithDebInfo" / "game_x64.dll",
        std::filesystem::path("game_rerelease") / "RelWithDebInfo" / "game_x64.dll",
        std::filesystem::path("src") / "game_rerelease" / "Debug" / "game_x64.dll",
        std::filesystem::path("game_rerelease") / "Debug" / "game_x64.dll"
    });

    out.classic_dll = find_first({
        std::filesystem::path("q2_classic") / "gamex86_64.dll",
        std::filesystem::path("gamex86_64.dll"),
        std::filesystem::path("src") / "game_classic" / "Release" / "gamex86_64.dll",
        std::filesystem::path("game_classic") / "Release" / "gamex86_64.dll",
        std::filesystem::path("src") / "game_classic" / "RelWithDebInfo" / "gamex86_64.dll",
        std::filesystem::path("game_classic") / "RelWithDebInfo" / "gamex86_64.dll",
        std::filesystem::path("src") / "game_classic" / "Debug" / "gamex86_64.dll",
        std::filesystem::path("game_classic") / "Debug" / "gamex86_64.dll"
    });

    out.yamagi_dll = find_first({
        std::filesystem::path("q2_classic") / "game.dll",
        std::filesystem::path("src") / "game_classic" / "Release" / "game.dll",
        std::filesystem::path("game_classic") / "Release" / "game.dll",
        std::filesystem::path("src") / "game_classic" / "RelWithDebInfo" / "game.dll",
        std::filesystem::path("game_classic") / "RelWithDebInfo" / "game.dll",
        std::filesystem::path("src") / "game_classic" / "Debug" / "game.dll",
        std::filesystem::path("game_classic") / "Debug" / "game.dll"
    });

    if (out.yamagi_dll.empty() && !out.classic_dll.empty()) {
        out.yamagi_dll = out.classic_dll;
    }

    return out;
}

std::vector<GameInstallTarget> ModPackager::DetectGameInstallTargets(const config::ResourceConfig& cfg) {
    std::vector<GameInstallTarget> out;
    std::unordered_set<std::string> seen_roots;

    for (const auto& spec : cfg.mounts) {
        if (!IsExistingDir(spec.path)) {
            continue;
        }

        const std::string leaf = util::ToLowerAscii(util::PathToUtf8(spec.path.filename()));
        if (leaf != "baseq2") {
            continue;
        }

        const std::filesystem::path engine_root = spec.path.parent_path();
        if (!IsExistingDir(engine_root)) {
            continue;
        }

        const std::string root_key = util::NormalizeVirtualPath(util::PathToUtf8(engine_root));
        if (!seen_roots.insert(root_key).second) {
            continue;
        }

        const std::string root_name = util::ToLowerAscii(util::PathToUtf8(engine_root.filename()));
        const std::string id_lower = util::ToLowerAscii(spec.id);

        GameInstallTarget target;
        target.engine_root = engine_root;
        target.source_mount_id = spec.id;

        auto find_exe = [&](const std::filesystem::path& dir, std::initializer_list<const char*> names)
            -> std::filesystem::path {
            for (const char* n : names) {
                const auto p = dir / n;
                if (util::IsExistingRegularFile(p)) {
                    return p;
                }
            }
            return {};
        };

        // Определяем тип движка: Remaster vs Q2RTX / Q2PRO / Yamagi
        std::filesystem::path remaster_exe = find_exe(engine_root, { "quake2ex_steam.exe", "quake2ex.exe" });
        if (remaster_exe.empty() && engine_root.has_parent_path()) {
            remaster_exe = find_exe(engine_root.parent_path(), { "quake2ex_steam.exe", "quake2ex.exe" });
        }

        const bool is_remaster =
            (root_name == "rerelease") ||
            !remaster_exe.empty() ||
            (id_lower.find("remaster") != std::string::npos) ||
            (id_lower.find("rerelease") != std::string::npos);

        if (is_remaster) {
            target.engine = GameEngineTarget::Remaster;
            target.label = "Quake II Remastered (" + spec.id + ")";
            target.executable_path = remaster_exe;
        } else {
            target.engine = GameEngineTarget::Classic;
            if (auto exe = find_exe(engine_root, { "q2rtx.exe" }); !exe.empty()) {
                target.label = "Quake II RTX (" + spec.id + ")";
                target.executable_path = exe;
            } else if (auto exe = find_exe(engine_root, { "q2pro.exe" }); !exe.empty()) {
                target.label = "Q2PRO (" + spec.id + ")";
                target.executable_path = exe;
            } else if (auto exe = find_exe(engine_root, { "yquake2.exe", "quake2.exe" }); !exe.empty()) {
                target.label = "Yamagi / Classic Quake II (" + spec.id + ")";
                target.executable_path = exe;
            } else {
                target.label = "Quake II Classic (" + spec.id + ")";
            }
        }

        out.push_back(std::move(target));
    }

    return out;
}

ModAuditReport ModPackager::AuditWorkspace(
    const std::filesystem::path& workspace_dir,
    const vfs::VirtualFileSystem* vfs,
    const DetectedGameDlls* dlls) {
    ModAuditReport report;

    if (!IsExistingDir(workspace_dir)) {
        report.issues.push_back(ModAuditIssue{
            AuditSeverity::Error, "Workspace", {},
            "Mod workspace directory does not exist: " + util::PathToUtf8(workspace_dir)
        });
        return report;
    }

    const auto files = CollectWorkspaceFiles(workspace_dir);
    report.total_files = files.size();
    for (const auto& f : files) {
        report.total_bytes += f.size;
        const std::string low = util::ToLowerAscii(f.rel_path);
        if (low.starts_with("maps/") && low.ends_with(".override.json")) ++report.map_patches;
        else if (low.starts_with("dialogues/") && low.ends_with(".json")) ++report.dialogue_files;
        else if (low.starts_with("models/dequake/") && low.ends_with("/actor.dqmodel.json")) ++report.baked_actors;
        else if (low.starts_with("pics/dequake/portraits/") &&
                 (low.ends_with(".png") || low.ends_with(".pcx"))) ++report.portrait_files;
        else if (low.starts_with("textures/")) ++report.texture_files;
        else if (low.starts_with("hud/") && low.ends_with(".json")) ++report.hud_files;
    }

    if (files.empty()) {
        report.issues.push_back(ModAuditIssue{
            AuditSeverity::Warning, "Workspace", {},
            "Workspace has no mod files yet (maps/, dialogues/, models/, remap_rules.json)."
        });
    }

    if (dlls) {
        if (!dlls->HasRemaster()) {
            report.issues.push_back(ModAuditIssue{
                AuditSeverity::Warning, "DLL", "game_x64.dll",
                "Remaster game_x64.dll not found (build target 'dequake_game_rerelease' in Release)."
            });
        }
        if (!dlls->HasClassic()) {
            report.issues.push_back(ModAuditIssue{
                AuditSeverity::Info, "DLL", "gamex86_64.dll",
                "Classic gamex86_64.dll not found (build target 'dequake_game_classic' if targeting Q2RTX/Yamagi)."
            });
        }
    }

    auto audit_entity_props = [&](const std::string& src_file, const nlohmann::json& props) {
        if (!props.is_object()) return;
        for (const auto& [k_raw, val] : props.items()) {
            if (!val.is_string()) continue;
            const std::string k = util::ToLowerTrimmed(k_raw);
            const std::string v = std::string(util::TrimAscii(val.get<std::string>()));
            if (v.empty()) continue;

            if (k == DEQ_KEY_CLASSNAME) {
                if (!CustomActorExists(workspace_dir, vfs, v)) {
                    report.issues.push_back(ModAuditIssue{
                        AuditSeverity::Error, "Models", src_file,
                        "Referenced custom actor '" + v + "' has no actor.dqmodel.json or player model."
                    });
                }
            } else if (k == DEQ_KEY_DIALOGUE) {
                if (!DialogueFileExists(workspace_dir, vfs, v)) {
                    report.issues.push_back(ModAuditIssue{
                        AuditSeverity::Error, "Dialogues", src_file,
                        "Referenced dialogue '" + v + "' not found in dialogues/."
                    });
                }
            } else if (k == DEQ_KEY_BANTER_SOUND) {
                if (!SoundExists(workspace_dir, vfs, v)) {
                    report.issues.push_back(ModAuditIssue{
                        AuditSeverity::Warning, "Maps", src_file,
                        "Banter sound '" + v + "' not found in workspace or VFS."
                    });
                }
            } else if (k == DEQ_KEY_MODEL && !v.starts_with('*')) {
                if (!ExistsInWorkspaceOrVfs(workspace_dir, vfs, v)) {
                    report.issues.push_back(ModAuditIssue{
                        AuditSeverity::Warning, "Models", src_file,
                        "Custom model '" + v + "' not found in workspace or VFS."
                    });
                }
            } else if (k == DEQ_KEY_MODEL2) {
                if (!ExistsInWorkspaceOrVfs(workspace_dir, vfs, v)) {
                    report.issues.push_back(ModAuditIssue{
                        AuditSeverity::Warning, "Models", src_file,
                        "Weapon model2 '" + v + "' not found in workspace or VFS."
                    });
                }
            }
        }
    };

    for (const auto& f : files) {
        const std::string low = util::ToLowerAscii(f.rel_path);

        // 1. Проверка карт (maps/*.override.json)
        if (low.starts_with("maps/") && low.ends_with(".override.json")) {
            const auto text = ReadFileText(f.disk_path);
            if (!text) continue;
            const auto root = nlohmann::json::parse(*text, nullptr, false);
            if (root.is_discarded() || !root.is_object()) {
                report.issues.push_back(ModAuditIssue{
                    AuditSeverity::Error, "Maps", f.rel_path, "Invalid JSON syntax."
                });
                continue;
            }
            if (root.contains("modified") && root["modified"].is_array()) {
                for (const auto& m : root["modified"]) {
                    if (m.is_object() && m.contains("set")) {
                        audit_entity_props(f.rel_path, m["set"]);
                    }
                }
            }
            if (root.contains("added") && root["added"].is_array()) {
                for (const auto& a : root["added"]) {
                    if (a.is_object() && a.contains("properties")) {
                        audit_entity_props(f.rel_path, a["properties"]);
                    }
                }
            }
            continue;
        }

        // 2. Проверка глобальных правил (remap_rules.json)
        if (low == "remap_rules.json") {
            const auto text = ReadFileText(f.disk_path);
            if (!text) continue;
            const auto root = nlohmann::json::parse(*text, nullptr, false);
            if (root.is_discarded() || !root.is_object()) {
                report.issues.push_back(ModAuditIssue{
                    AuditSeverity::Error, "Maps", f.rel_path, "Invalid JSON syntax in remap_rules.json."
                });
                continue;
            }
            if (root.contains("rules") && root["rules"].is_array()) {
                for (const auto& r : root["rules"]) {
                    if (!r.is_object() || !r.value("enabled", true)) continue;
                    const std::string to_cls = r.value("to", r.value("to_classname", std::string{}));
                    if (!to_cls.empty() && !CustomActorExists(workspace_dir, vfs, to_cls)) {
                        report.issues.push_back(ModAuditIssue{
                            AuditSeverity::Error, "Models", f.rel_path,
                            "Global remap target '" + to_cls + "' has no actor.dqmodel.json or player model."
                        });
                    }
                    if (r.contains("set")) {
                        audit_entity_props(f.rel_path, r["set"]);
                    }
                }
            }
            continue;
        }

        // 3. Проверка диалогов (dialogues/*.dlg.json)
        if (low.starts_with("dialogues/") && low.ends_with(".json")) {
            const auto text = ReadFileText(f.disk_path);
            if (!text) continue;
            const auto root = nlohmann::json::parse(*text, nullptr, false);
            if (root.is_discarded() || !root.is_object()) {
                report.issues.push_back(ModAuditIssue{
                    AuditSeverity::Error, "Dialogues", f.rel_path, "Invalid JSON syntax."
                });
                continue;
            }

            if (const std::string dp = root.value("portrait", root.value("default_portrait", std::string{}));
                !dp.empty() && !PortraitExists(workspace_dir, vfs, dp)) {
                report.issues.push_back(ModAuditIssue{
                    AuditSeverity::Warning, "Dialogues", f.rel_path,
                    "Default portrait '" + dp + "' not found under pics/."
                });
            }

            std::unordered_set<std::string> node_ids;
            const auto nodes_it = root.find("nodes");
            if (nodes_it == root.end() || (!nodes_it->is_object() && !nodes_it->is_array())) {
                report.issues.push_back(ModAuditIssue{
                    AuditSeverity::Error, "Dialogues", f.rel_path, "Dialogue has no 'nodes' section."
                });
                continue;
            }

            auto collect_and_check_actions = [&](const nlohmann::json& actions) {
                if (!actions.is_array()) return;
                for (const auto& act : actions) {
                    if (!act.is_object()) continue;
                    const std::string type = util::ToLowerTrimmed(act.value("type", std::string{}));
                    if (type == "play_sound") {
                        const std::string snd = act.value("value", act.value("key", std::string{}));
                        if (!snd.empty() && !SoundExists(workspace_dir, vfs, snd)) {
                            report.issues.push_back(ModAuditIssue{
                                AuditSeverity::Warning, "Dialogues", f.rel_path,
                                "Action play_sound '" + snd + "' not found in workspace or VFS."
                            });
                        }
                    }
                }
            };

            if (nodes_it->is_object()) {
                for (const auto& [nid, _] : nodes_it->items()) {
                    node_ids.insert(util::ToLowerTrimmed(nid));
                }
            } else {
                for (const auto& n : *nodes_it) {
                    if (n.is_object()) {
                        const std::string nid = util::ToLowerTrimmed(n.value("id", std::string{}));
                        if (!nid.empty()) node_ids.insert(nid);
                    }
                }
            }

            const std::string start_id = util::ToLowerTrimmed(root.value("start_node", std::string("start")));
            if (!start_id.empty() && !node_ids.contains(start_id)) {
                report.issues.push_back(ModAuditIssue{
                    AuditSeverity::Error, "Dialogues", f.rel_path,
                    "start_node '" + start_id + "' does not exist in nodes."
                });
            }

            auto check_node = [&](const std::string& nid, const nlohmann::json& node) {
                if (!node.is_object()) return;
                const std::string por = node.value("portrait", std::string{});
                if (!por.empty() && !PortraitExists(workspace_dir, vfs, por)) {
                    report.issues.push_back(ModAuditIssue{
                        AuditSeverity::Warning, "Dialogues", f.rel_path,
                        "Node '" + nid + "' portrait '" + por + "' not found under pics/."
                    });
                }
                const std::string snd = node.value("sound", std::string{});
                if (!snd.empty() && !SoundExists(workspace_dir, vfs, snd)) {
                    report.issues.push_back(ModAuditIssue{
                        AuditSeverity::Warning, "Dialogues", f.rel_path,
                        "Node '" + nid + "' sound '" + snd + "' not found in workspace or VFS."
                    });
                }
                if (node.contains("on_enter")) {
                    collect_and_check_actions(node["on_enter"]);
                }
                if (node.contains("choices") && node["choices"].is_array()) {
                    for (const auto& ch : node["choices"]) {
                        if (!ch.is_object()) continue;
                        const std::string nxt = util::ToLowerTrimmed(ch.value("next", std::string{}));
                        if (!nxt.empty() && nxt != "exit" && nxt != "end" && nxt != "close" && !node_ids.contains(nxt)) {
                            report.issues.push_back(ModAuditIssue{
                                AuditSeverity::Error, "Dialogues", f.rel_path,
                                "Node '" + nid + "' choice jumps to missing node '" + nxt + "'."
                            });
                        }
                        if (ch.contains("actions")) {
                            collect_and_check_actions(ch["actions"]);
                        }
                    }
                }
            };

            if (nodes_it->is_object()) {
                for (const auto& [nid, node] : nodes_it->items()) {
                    check_node(nid, node);
                }
            } else {
                for (const auto& node : *nodes_it) {
                    if (node.is_object()) {
                        check_node(node.value("id", std::string("?")), node);
                    }
                }
            }
            continue;
        }

        // 4. Проверка запечённых актёров (models/dequake/*/actor.dqmodel.json)
        if (low.starts_with("models/dequake/") && low.ends_with("/actor.dqmodel.json")) {
            const auto text = ReadFileText(f.disk_path);
            if (!text) continue;
            const auto root = nlohmann::json::parse(*text, nullptr, false);
            if (root.is_discarded() || !root.is_object()) {
                report.issues.push_back(ModAuditIssue{
                    AuditSeverity::Error, "Models", f.rel_path, "Invalid JSON in actor.dqmodel.json."
                });
                continue;
            }
            auto check_rel = [&](const char* key, AuditSeverity sev) {
                if (root.contains(key) && root[key].is_string()) {
                    const std::string p = root[key].get<std::string>();
                    if (!p.empty() && !ExistsInWorkspaceOrVfs(workspace_dir, vfs, p)) {
                        report.issues.push_back(ModAuditIssue{
                            sev, "Models", f.rel_path,
                            std::string("Missing file for '") + key + "': " + p
                        });
                    }
                }
            };
            check_rel("model", AuditSeverity::Error);
            check_rel("weapon_model", AuditSeverity::Warning);
            check_rel("md5_model", AuditSeverity::Warning);
            check_rel("md5_anim", AuditSeverity::Warning);

            if (root.contains("skins") && root["skins"].is_array()) {
                for (const auto& s : root["skins"]) {
                    if (!s.is_object()) continue;
                    const std::string sp = s.value("path", std::string{});
                    if (!sp.empty() && !ExistsInWorkspaceOrVfs(workspace_dir, vfs, sp)) {
                        report.issues.push_back(ModAuditIssue{
                            AuditSeverity::Error, "Models", f.rel_path,
                            "Missing skin texture: " + sp
                        });
                    }
                }
            }
            continue;
        }

        // 5. Проверка HUD и текстурных патчей (валидность JSON)
        if ((low.starts_with("hud/") && low.ends_with(".json")) ||
            low == "texture_remap.json" ||
            (low.starts_with("maps/") && low.ends_with(".texoverride.json"))) {
            const auto text = ReadFileText(f.disk_path);
            if (!text) continue;
            const auto root = nlohmann::json::parse(*text, nullptr, false);
            if (root.is_discarded() || !root.is_object()) {
                report.issues.push_back(ModAuditIssue{
                    AuditSeverity::Error,
                    low.starts_with("hud/") ? "HUD" : "Textures",
                    f.rel_path,
                    "Invalid JSON syntax."
                });
            }
        }
    }

    return report;
}

ModInstallResult ModPackager::InstallOrUpdateMod(const ModInstallOptions& options) {
    ModInstallResult result;

    if (!IsExistingDir(options.workspace_dir)) {
        result.error_message = "Workspace directory does not exist: " + util::PathToUtf8(options.workspace_dir);
        return result;
    }
    if (!IsExistingDir(options.engine_root)) {
        result.error_message = "Target Quake II directory does not exist: " + util::PathToUtf8(options.engine_root);
        return result;
    }

    const std::string mod_name = SanitizeModFolderName(options.mod_folder_name);
    const std::filesystem::path target_mod_dir = options.engine_root / Utf8ToPath(mod_name);
    result.installed_mod_dir = target_mod_dir;

    std::error_code ec;
    std::filesystem::create_directories(target_mod_dir, ec);
    if (ec) {
        result.error_message = "Failed to create mod folder: " + util::PathToUtf8(target_mod_dir) +
                               " (" + ec.message() + ")";
        return result;
    }

    const bool same_dir = std::filesystem::equivalent(options.workspace_dir, target_mod_dir, ec) && !ec;
    result.in_place_workspace = same_dir;

    // 1. Синхронизация файлов ассетов/патчей (если workspace не совпадает с папкой установки)
    if (!same_dir) {
        const auto ws_files = CollectWorkspaceFiles(options.workspace_dir);
        std::set<std::string> current_deployed;

        for (const auto& f : ws_files) {
            const std::filesystem::path dst = target_mod_dir / Utf8ToPath(f.rel_path);
            bool copied = false;
            std::uint64_t bytes = 0;
            std::string err;
            if (!CopyFileSmart(f.disk_path, dst, false, copied, bytes, err)) {
                result.error_message = err;
                return result;
            }
            if (copied) {
                ++result.files_copied;
                result.bytes_copied += bytes;
            } else {
                ++result.files_skipped_unchanged;
            }
            current_deployed.insert(util::NormalizeVirtualPath(f.rel_path));
        }

        // Безопасная очистка устаревших файлов (удаляем только то, что раньше скопировал Dequake Studio)
        const std::filesystem::path manifest_path = target_mod_dir / kDeployManifestName;
        if (options.clean_obsolete_files && util::IsExistingRegularFile(manifest_path)) {
            if (const auto text = ReadFileText(manifest_path)) {
                const auto prev = nlohmann::json::parse(*text, nullptr, false);
                if (!prev.is_discarded() && prev.is_object() &&
                    prev.contains("files") && prev["files"].is_array()) {
                    for (const auto& item : prev["files"]) {
                        if (!item.is_string()) continue;
                        const std::string rel = util::NormalizeVirtualPath(item.get<std::string>());
                        if (rel.empty() || rel.starts_with("save/") || current_deployed.contains(rel)) {
                            continue;
                        }
                        const auto obsolete_path = target_mod_dir / Utf8ToPath(rel);
                        if (util::IsExistingRegularFile(obsolete_path)) {
                            std::filesystem::remove(obsolete_path, ec);
                            if (!ec) {
                                ++result.files_removed;
                            }
                        }
                    }
                }
            }
        }

        // Сохраняем обновлённый список задеплоенных файлов
        nlohmann::json manifest;
        manifest["schema_version"] = 1;
        manifest["mod_folder"] = mod_name;
        manifest["files"] = nlohmann::json::array();
        for (const auto& rel : current_deployed) {
            manifest["files"].push_back(rel);
        }
        std::string merr;
        if (!WriteTextFile(manifest_path, manifest.dump(2) + "\n", &merr)) {
            result.warnings.push_back(merr);
        }
    } else {
        result.warnings.push_back(
            "Workspace directory is already the target mod folder: skipped copying assets onto themselves.");
    }

    // 2. Установка/обновление игровой DLL
    if (options.install_dll) {
        auto deploy_dll = [&](const std::filesystem::path& src_dll, const char* dst_filename) -> bool {
            if (src_dll.empty() || !util::IsExistingRegularFile(src_dll)) {
                result.warnings.push_back(
                    std::string("DLL not found (skipped): ") + dst_filename);
                return true;
            }
            const std::filesystem::path dst_dll = target_mod_dir / dst_filename;
            bool copied = false;
            std::uint64_t bytes = 0;
            std::string err;
            if (!CopyFileSmart(src_dll, dst_dll, false, copied, bytes, err)) {
                result.error_message =
                    std::string("Cannot update ") + dst_filename +
                    " (is Quake II currently running? Close the game and retry).\n" + err;
                return false;
            }
            if (copied) {
                result.dll_updated = true;
                result.bytes_copied += bytes;
            }
            return true;
        };

        if (options.engine == GameEngineTarget::Remaster) {
            if (!deploy_dll(options.dlls.rerelease_dll, "game_x64.dll")) {
                return result;
            }
        } else {
            if (!deploy_dll(options.dlls.classic_dll, "gamex86_64.dll")) {
                return result;
            }
            const auto& y_src = options.dlls.yamagi_dll.empty()
                ? options.dlls.classic_dll
                : options.dlls.yamagi_dll;
            if (!deploy_dll(y_src, "game.dll")) {
                return result;
            }
        }
    }

    // 3. Генерация скрипта запуска play_<mod>.bat в корне движка
    if (options.create_launch_script) {
        const std::filesystem::path bat_path = options.engine_root / ("play_" + mod_name + ".bat");
        const std::string bat_text = BuildLaunchBatContent(
            options.executable_path,
            options.engine,
            mod_name,
            options.start_map,
            options.extra_launch_args);
        std::string berr;
        if (WriteTextFile(bat_path, bat_text, &berr)) {
            result.launch_script_path = bat_path;
        } else {
            result.warnings.push_back(berr);
        }
    }

    result.success = true;
    return result;
}

ModPackageResult ModPackager::PackageRelease(const ModPackageOptions& options) {
    ModPackageResult result;

    if (!IsExistingDir(options.workspace_dir)) {
        result.error_message = "Workspace directory does not exist: " + util::PathToUtf8(options.workspace_dir);
        return result;
    }
    if (!options.export_zip && !options.export_folder) {
        result.error_message = "Select at least one output target (.zip archive or release folder).";
        return result;
    }

    const std::string mod_name = SanitizeModFolderName(options.mod_folder_name);
    const auto ws_files = CollectWorkspaceFiles(options.workspace_dir);

    const std::string readme_text = BuildReadmeContent(options, mod_name);
    const std::string mod_info_text = BuildModInfoJson(options, mod_name);
    const std::string remaster_bat = BuildLaunchBatContent(
        {}, GameEngineTarget::Remaster, mod_name, options.start_map, {});
    const std::string classic_bat = BuildLaunchBatContent(
        {}, GameEngineTarget::Classic, mod_name, options.start_map, {});

    const bool has_remaster_dll = options.include_remaster_dll &&
                                  util::IsExistingRegularFile(options.dlls.rerelease_dll);
    const bool has_classic_dll = options.include_classic_dll &&
                                 util::IsExistingRegularFile(options.dlls.classic_dll);
    const std::filesystem::path yamagi_src = options.dlls.yamagi_dll.empty()
        ? options.dlls.classic_dll
        : options.dlls.yamagi_dll;
    const bool has_yamagi_dll = options.include_classic_dll &&
                                util::IsExistingRegularFile(yamagi_src);

    if (options.include_remaster_dll && !has_remaster_dll) {
        result.warnings.push_back("Remaster game_x64.dll not found — omitted from package.");
    }
    if (options.include_classic_dll && !has_classic_dll) {
        result.warnings.push_back("Classic gamex86_64.dll not found — omitted from package.");
    }

    // --- 1. Упаковка в .zip через miniz ---
    if (options.export_zip) {
        if (options.output_zip_path.empty()) {
            result.error_message = "Output .zip path is empty.";
            return result;
        }
        std::error_code ec;
        if (options.output_zip_path.has_parent_path()) {
            std::filesystem::create_directories(options.output_zip_path.parent_path(), ec);
        }

#ifdef _WIN32
        std::FILE* fp = _wfopen(options.output_zip_path.c_str(), L"wb");
#else
        std::FILE* fp = std::fopen(options.output_zip_path.c_str(), "wb");
#endif
        if (!fp) {
            result.error_message = "Failed to create ZIP archive: " + util::PathToUtf8(options.output_zip_path);
            return result;
        }

        mz_zip_archive zip{};
        if (!mz_zip_writer_init_cfile(&zip, fp, 0)) {
            std::fclose(fp);
            result.error_message = "miniz failed to initialize ZIP writer.";
            return result;
        }

        auto fail_zip = [&](const std::string& err) -> ModPackageResult {
            mz_zip_writer_end(&zip);
            std::fclose(fp);
            std::error_code rm_ec;
            std::filesystem::remove(options.output_zip_path, rm_ec);
            result.error_message = err;
            return result;
        };

        std::string err;
        for (const auto& f : ws_files) {
            const std::string entry = mod_name + "/" + f.rel_path;
            if (!AddDiskFileToZip(zip, f.disk_path, entry, result.uncompressed_bytes, err)) {
                return fail_zip(err);
            }
            ++result.files_packed;
        }

        if (has_remaster_dll) {
            if (!AddDiskFileToZip(zip, options.dlls.rerelease_dll, mod_name + "/game_x64.dll",
                                  result.uncompressed_bytes, err)) {
                return fail_zip(err);
            }
            ++result.files_packed;
        }
        if (has_classic_dll) {
            if (!AddDiskFileToZip(zip, options.dlls.classic_dll, mod_name + "/gamex86_64.dll",
                                  result.uncompressed_bytes, err)) {
                return fail_zip(err);
            }
            ++result.files_packed;
        }
        if (has_yamagi_dll) {
            if (!AddDiskFileToZip(zip, yamagi_src, mod_name + "/game.dll",
                                  result.uncompressed_bytes, err)) {
                return fail_zip(err);
            }
            ++result.files_packed;
        }

        if (!AddBytesToZip(zip, mod_name + "/mod_info.json",
                           mod_info_text.data(), mod_info_text.size(), err) ||
            !AddBytesToZip(zip, "README_INSTALL.txt",
                           readme_text.data(), readme_text.size(), err)) {
            return fail_zip(err);
        }
        result.files_packed += 2U;
        result.uncompressed_bytes += mod_info_text.size() + readme_text.size();

        if (options.include_launch_scripts) {
            if (options.include_remaster_dll) {
                if (!AddBytesToZip(zip, "play_" + mod_name + "_remaster.bat",
                                   remaster_bat.data(), remaster_bat.size(), err)) {
                    return fail_zip(err);
                }
                ++result.files_packed;
                result.uncompressed_bytes += remaster_bat.size();
            }
            if (options.include_classic_dll) {
                if (!AddBytesToZip(zip, "play_" + mod_name + "_classic.bat",
                                   classic_bat.data(), classic_bat.size(), err)) {
                    return fail_zip(err);
                }
                ++result.files_packed;
                result.uncompressed_bytes += classic_bat.size();
            }
        }

        if (!mz_zip_writer_finalize_archive(&zip)) {
            return fail_zip("miniz failed to finalize ZIP archive.");
        }
        mz_zip_writer_end(&zip);
        std::fclose(fp);

        result.zip_path = options.output_zip_path;
        result.zip_bytes = std::filesystem::file_size(options.output_zip_path, ec);
    }

    // --- 2. Экспорт чистой релизной папки ---
    if (options.export_folder) {
        if (options.output_folder_dir.empty()) {
            result.error_message = "Output release folder path is empty.";
            return result;
        }
        const std::filesystem::path mod_out = options.output_folder_dir / Utf8ToPath(mod_name);
        std::error_code ec;
        std::filesystem::create_directories(mod_out, ec);
        if (ec) {
            result.error_message = "Failed to create release folder: " + util::PathToUtf8(mod_out);
            return result;
        }

        std::size_t folder_files = 0;
        std::uint64_t folder_bytes = 0;
        for (const auto& f : ws_files) {
            bool copied = false;
            std::uint64_t b = 0;
            std::string err;
            if (!CopyFileSmart(f.disk_path, mod_out / Utf8ToPath(f.rel_path), true, copied, b, err)) {
                result.error_message = err;
                return result;
            }
            ++folder_files;
            folder_bytes += b;
        }

        auto copy_dll_to_release = [&](const std::filesystem::path& src, const char* name) -> bool {
            bool copied = false;
            std::uint64_t b = 0;
            std::string err;
            if (!CopyFileSmart(src, mod_out / name, true, copied, b, err)) {
                result.error_message = err;
                return false;
            }
            ++folder_files;
            folder_bytes += b;
            return true;
        };

        if (has_remaster_dll && !copy_dll_to_release(options.dlls.rerelease_dll, "game_x64.dll")) return result;
        if (has_classic_dll && !copy_dll_to_release(options.dlls.classic_dll, "gamex86_64.dll")) return result;
        if (has_yamagi_dll && !copy_dll_to_release(yamagi_src, "game.dll")) return result;

        std::string werr;
        WriteTextFile(mod_out / "mod_info.json", mod_info_text, &werr);
        WriteTextFile(options.output_folder_dir / "README_INSTALL.txt", readme_text, &werr);
        if (options.include_launch_scripts) {
            if (options.include_remaster_dll) {
                WriteTextFile(options.output_folder_dir / ("play_" + mod_name + "_remaster.bat"), remaster_bat, &werr);
            }
            if (options.include_classic_dll) {
                WriteTextFile(options.output_folder_dir / ("play_" + mod_name + "_classic.bat"), classic_bat, &werr);
            }
        }

        result.folder_path = mod_out;
        if (!options.export_zip) {
            result.files_packed = folder_files;
            result.uncompressed_bytes = folder_bytes;
        }
    }

    result.success = true;
    return result;
}

} // namespace dequake::packaging
