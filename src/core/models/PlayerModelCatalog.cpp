#include "models/PlayerModelCatalog.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <unordered_set>

namespace dequake::models {

namespace {

constexpr std::array<std::string_view, 4> kSkinExtensions = { ".pcx", ".png", ".tga", ".jpg" };

bool IsAuxiliaryTextureStem(std::string_view stem) noexcept {
    if (stem.empty() || stem.ends_with("_i") || stem == "weapon" || stem.starts_with("w_")) {
        return true;
    }
    static constexpr std::array<std::string_view, 9> kAuxSuffixes = {
        "_bump", "_norm", "_normal", "_roughness", "_metallic",
        "_glow", "_light", "_emissive", "_specular"
    };
    for (const auto suf : kAuxSuffixes) {
        if (stem.ends_with(suf)) {
            return true;
        }
    }
    return false;
}

bool ExtractPlayerModelDir(
    std::string_view tris_virtual_path,
    std::string& out_model_name,
    std::string& out_vfs_dir) {
    if (util::FileName(tris_virtual_path) != "tris.md2") {
        return false;
    }

    std::size_t after_players = std::string_view::npos;
    if (tris_virtual_path.starts_with("players/")) {
        after_players = 8U;
    } else if (const std::size_t pos = tris_virtual_path.find("/players/"); pos != std::string_view::npos) {
        // Отсекаем Quake III (models/players/...) — там другая структура и формат .md3
        if (pos >= 6U && tris_virtual_path.substr(pos - 6U, 6U) == "models") {
            return false;
        }
        after_players = pos + 9U;
    } else {
        return false;
    }

    const std::string_view tail = tris_virtual_path.substr(after_players);
    const std::size_t slash = tail.find('/');
    if (slash == std::string_view::npos || slash == 0) {
        return false;
    }

    const std::string_view remainder = tail.substr(slash + 1U);
    if (remainder != "tris.md2") {
        return false;
    }

    out_model_name = std::string(tail.substr(0, slash));
    out_vfs_dir = util::ParentDir(tris_virtual_path);
    return !out_model_name.empty();
}

std::string PickDefaultSkin(
    std::string_view model_name,
    const std::vector<std::string>& skins) {
    if (skins.empty()) {
        return std::string(model_name) + "/" + PlayerModelCatalog::DefaultSkinStemForModel(model_name);
    }

    const std::string preferred = std::string(model_name) + "/" +
                                  PlayerModelCatalog::DefaultSkinStemForModel(model_name);
    for (const auto& s : skins) {
        if (util::EqualsIgnoreCase(s, preferred)) {
            return s;
        }
    }

    const std::string def_name = std::string(model_name) + "/default";
    for (const auto& s : skins) {
        if (util::EqualsIgnoreCase(s, def_name)) {
            return s;
        }
    }

    const std::string ctf_prefix = std::string(model_name) + "/ctf_";
    for (const auto& s : skins) {
        if (!s.starts_with(ctf_prefix)) {
            return s;
        }
    }

    return skins.front();
}

std::string PickDefaultWeapon(
    std::string_view model_name,
    const std::vector<std::string>& weapons) {
    if (weapons.empty()) {
        return {};
    }

    static constexpr std::array<std::string_view, 3> kPreferredFiles = {
        "w_machinegun.md2",
        "w_blaster.md2",
        "weapon.md2"
    };
    for (const auto pref_file : kPreferredFiles) {
        const std::string target = "players/" + std::string(model_name) + "/" + std::string(pref_file);
        for (const auto& w : weapons) {
            if (util::EqualsIgnoreCase(w, target)) {
                return w;
            }
        }
    }
    return weapons.front();
}

} // namespace

std::string PlayerModelCatalog::DefaultSkinStemForModel(std::string_view model_name) {
    if (util::EqualsIgnoreCase(model_name, "male"))   return "grunt";
    if (util::EqualsIgnoreCase(model_name, "female")) return "athena";
    if (util::EqualsIgnoreCase(model_name, "cyborg")) return "oni911";
    return std::string(model_name);
}

PlayerModelCatalog PlayerModelCatalog::BuildFromVfs(const vfs::VirtualFileSystem& vfs) {
    struct Bucket {
        std::unordered_set<std::string> vfs_dirs;
        std::unordered_set<std::string> skins;
        std::unordered_set<std::string> weapons;
    };

    std::map<std::string, Bucket> buckets;

    for (const auto& entry : vfs.FindByExtension(".md2")) {
        std::string model_name;
        std::string vfs_dir;
        if (ExtractPlayerModelDir(entry.virtual_path, model_name, vfs_dir)) {
            buckets[model_name].vfs_dirs.insert(std::move(vfs_dir));
        }
    }

    PlayerModelCatalog catalog;
    catalog.models_.reserve(buckets.size());

    for (auto& [model_name, bucket] : buckets) {
        for (const auto& dir : bucket.vfs_dirs) {
            for (const auto ext : kSkinExtensions) {
                for (const auto& entry : vfs.FindInDirectory(dir, ext, false)) {
                    const std::string stem = util::FileStem(entry.virtual_path);
                    if (!IsAuxiliaryTextureStem(stem)) {
                        bucket.skins.insert(model_name + "/" + stem);
                    }
                }
            }

            for (const auto& entry : vfs.FindInDirectory(dir, ".md2", false)) {
                const std::string_view fname = util::FileName(entry.virtual_path);
                if (fname == "weapon.md2" || fname.starts_with("w_")) {
                    bucket.weapons.insert("players/" + model_name + "/" + std::string(fname));
                }
            }
        }

        PlayerModelInfo info;
        info.name = model_name;
        info.model_path = "players/" + model_name + "/tris.md2";

        info.skins.assign(bucket.skins.begin(), bucket.skins.end());
        std::sort(info.skins.begin(), info.skins.end());
        info.default_skin = PickDefaultSkin(model_name, info.skins);

        info.weapons.assign(bucket.weapons.begin(), bucket.weapons.end());
        std::sort(info.weapons.begin(), info.weapons.end());
        info.default_weapon = PickDefaultWeapon(model_name, info.weapons);

        const std::size_t idx = catalog.models_.size();
        catalog.index_by_name_[info.name] = idx;
        catalog.models_.push_back(std::move(info));
    }

    return catalog;
}

std::string PlayerModelCatalog::FindSkinTexturePath(
    const vfs::VirtualFileSystem& vfs,
    std::string_view model_virtual_path,
    std::string_view preferred_skin_stem) {
    const std::string dir = util::ParentDir(util::NormalizeVirtualPath(model_virtual_path));
    if (dir.empty()) {
        return {};
    }

    // Определяем имя папки модели (например, "female" из ".../players/female/")
    std::string folder_name;
    if (dir.size() >= 2U) {
        const std::string_view trimmed(dir.data(), dir.size() - 1U);
        folder_name = std::string(util::FileName(trimmed));
    }

    const std::string explicit_stem = util::ToLowerTrimmed(preferred_skin_stem);
    const std::string default_stem = DefaultSkinStemForModel(folder_name);

    std::string default_match;
    std::string first_non_ctf;
    std::string first_any;

    for (const auto ext : kSkinExtensions) {
        for (const auto& entry : vfs.FindInDirectory(dir, ext, false)) {
            const std::string& p = entry.virtual_path;
            const std::string stem = util::FileStem(p);
            if (IsAuxiliaryTextureStem(stem)) {
                continue;
            }
            if (!explicit_stem.empty() && util::EqualsIgnoreCase(stem, explicit_stem)) {
                return p;
            }
            if (default_match.empty() && util::EqualsIgnoreCase(stem, default_stem)) {
                default_match = p;
            }
            if (first_non_ctf.empty() && !stem.starts_with("ctf_")) {
                first_non_ctf = p;
            }
            if (first_any.empty()) {
                first_any = p;
            }
        }
    }

    if (!default_match.empty()) return default_match;
    if (!first_non_ctf.empty()) return first_non_ctf;
    return first_any;
}

const PlayerModelInfo* PlayerModelCatalog::FindByName(std::string_view name) const noexcept {
    const std::string lower = util::ToLowerTrimmed(name);
    if (const auto it = index_by_name_.find(lower); it != index_by_name_.end()) {
        return &models_[it->second];
    }
    return nullptr;
}

void PlayerModelCatalog::Clear() noexcept {
    models_.clear();
    index_by_name_.clear();
}

} // namespace dequake::models