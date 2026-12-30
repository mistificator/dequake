#include "models/WeaponCatalog.hpp"
#include "models/ModelLoader.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <string_view>
#include <unordered_set>

namespace dequake::models {

namespace {

std::string PrettyWeaponTitle(std::string_view raw_stem) {
    const std::string lower = util::ToLowerAscii(raw_stem);
    if (lower == "w_blaster")       return "Blaster";
    if (lower == "w_shotgun")       return "Shotgun";
    if (lower == "w_sshotgun")      return "Super Shotgun";
    if (lower == "w_machinegun")    return "Machinegun";
    if (lower == "w_chaingun")      return "Chaingun";
    if (lower == "w_glauncher")     return "Grenade Launcher";
    if (lower == "w_rlauncher")     return "Rocket Launcher";
    if (lower == "w_hyperblaster")  return "Hyperblaster";
    if (lower == "w_railgun")       return "Railgun";
    if (lower == "w_bfg")           return "BFG10K";
    if (lower == "w_chainfist")     return "Chainfist";
    if (lower == "w_etfrifle")      return "ETF Rifle";
    if (lower == "w_phalanx")       return "Phalanx";
    if (lower == "w_plasma")        return "Plasma Beam";
    if (lower == "w_proxlaunch")    return "Prox Launcher";
    if (lower == "w_ripper")        return "Ion Ripper";
    if (lower == "w_trap")          return "Trap";
    if (lower == "w_disrupt")       return "Disruptor";
    if (lower == "weapon")          return "Default Weapon";

    std::string out(raw_stem);
    if (util::StartsWithIgnoreCase(out, "w_")) {
        out.erase(0, 2);
    }
    bool cap_next = true;
    for (char& ch : out) {
        if (ch == '_' || ch == '-') {
            ch = ' ';
            cap_next = true;
        } else if (cap_next) {
            ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
            cap_next = false;
        }
    }
    return out;
}

int Q2WeaponPriority(std::string_view stem_lower) noexcept {
    if (stem_lower == "w_machinegun")   return 0;
    if (stem_lower == "w_blaster")      return 1;
    if (stem_lower == "w_shotgun")      return 2;
    if (stem_lower == "w_sshotgun")     return 3;
    if (stem_lower == "w_chaingun")     return 4;
    if (stem_lower == "w_hyperblaster") return 5;
    if (stem_lower == "w_railgun")      return 6;
    if (stem_lower == "w_rlauncher")    return 7;
    if (stem_lower == "w_glauncher")    return 8;
    if (stem_lower == "w_bfg")          return 9;
    if (stem_lower == "weapon")         return 10;
    return 50;
}

bool IsSelfWeaponModel(std::string_view norm_path) noexcept {
    const std::string_view fname = util::FileName(norm_path);
    if (util::StartsWithIgnoreCase(fname, "w_") ||
        util::StartsWithIgnoreCase(fname, "v_") ||
        util::EqualsIgnoreCase(fname, "weapon.md2") ||
        util::EqualsIgnoreCase(fname, "weapon.md5mesh")) {
        return true;
    }
    return util::ContainsIgnoreCase(norm_path, "/weapons/") ||
           util::ContainsIgnoreCase(norm_path, "/weapons2/");
}

bool IsAuxiliaryWorldWeaponPart(
    std::string_view stem_lower,
    std::string_view rel_path = {},
    bool filter_pickups = true) noexcept {
    if (stem_lower.empty() || stem_lower.starts_with("v_") ||
        (filter_pickups && stem_lower.starts_with("g_"))) {
        return true;
    }

    // Отсеиваем папки pickup-моделей Quake II (g_*) и viewmodel-папки (v_*) при глобальном сканировании
    if (!rel_path.empty()) {
        std::size_t pos = 0;
        while (pos < rel_path.size()) {
            const std::size_t slash = rel_path.find('/', pos);
            const std::size_t len = (slash == std::string_view::npos)
                                        ? (rel_path.size() - pos)
                                        : (slash - pos);
            const std::string_view seg = rel_path.substr(pos, len);
            if ((filter_pickups && seg.starts_with("g_")) ||
                seg.starts_with("v_") ||
                seg == "view" ||
                seg == "viewmodel") {
                return true;
            }
            if (slash == std::string_view::npos) {
                break;
            }
            pos = slash + 1U;
        }
    }

    static constexpr std::array<std::string_view, 15> kSkipSubstrings = {
        "_flash", "_hand", "_barrel", "_barrels", "_stand",
        "_scope", "_clip", "_ammo", "_shell", "_brass",
        "_muzzle", "_view", "viewmodel", "_1st", "_fp"
    };
    for (const auto sub : kSkipSubstrings) {
        if (stem_lower.find(sub) != std::string_view::npos) {
            return true;
        }
    }
    return false;
}

std::string ParentDirOfDir(std::string_view dir_with_slash) {
    if (dir_with_slash.empty()) return {};
    std::string_view trimmed = dir_with_slash;
    if (trimmed.ends_with('/')) {
        trimmed.remove_suffix(1U);
    }
    return util::ParentDir(trimmed);
}

std::string StripTrailingSlash(std::string_view dir_with_slash) {
    std::string_view trimmed = dir_with_slash;
    while (!trimmed.empty() && trimmed.ends_with('/')) {
        trimmed.remove_suffix(1U);
    }
    return std::string(trimmed);
}

std::string DetectMd5WeaponJoint(const ModelAsset& asset) {
    static constexpr std::array<std::string_view, 10> kCandidates = {
        "tag_weapon", "attacher", "weapon", "w_bone",
        "r_hand", "hand_r", "rhand", "R_Wrist", "wrist_r", "gun"
    };
    for (const auto cand : kCandidates) {
        for (const auto& node : asset.nodes) {
            if (util::EqualsIgnoreCase(node.name, cand)) {
                return node.name;
            }
        }
    }
    return {};
}

struct RankedWeaponOption {
    WeaponAttachmentOption option;
    bool is_external = false;
};

void CollectQ2VWeapInDir(
    const vfs::VirtualFileSystem& vfs,
    const std::string& dir,
    std::string_view ext,
    std::unordered_set<std::string>& seen_paths,
    std::vector<RankedWeaponOption>& out,
    bool is_external = false) {
    if (dir.empty()) return;

    const std::string dir_label = is_external ? StripTrailingSlash(dir) : std::string{};
    for (const auto& entry : vfs.FindInDirectory(dir, ext, false)) {
        const std::string stem_lower = util::ToLowerAscii(util::FileStem(entry.virtual_path));
        const bool is_vweap = stem_lower.starts_with("w_") || stem_lower == "weapon";
        if (!is_vweap) continue;
        if (!seen_paths.insert(entry.virtual_path).second) continue;

        WeaponAttachmentOption opt;
        opt.label = PrettyWeaponTitle(stem_lower) + " (" + std::string(util::FileName(entry.virtual_path));
        if (!dir_label.empty()) {
            opt.label += " — " + dir_label;
        }
        opt.label += ")";
        opt.mesh_path = entry.virtual_path;
        opt.attach_joint.clear(); // Q2 VWeap делит систему координат с телом
        opt.sync_with_primary = true;
        out.push_back(RankedWeaponOption{ std::move(opt), is_external });
    }
}

void CollectTagWeaponsInDir(
    const vfs::VirtualFileSystem& vfs,
    const std::string& weapons_dir,
    std::initializer_list<std::string_view> exts,
    const std::string& attach_joint,
    std::unordered_set<std::string>& seen_paths,
    std::vector<RankedWeaponOption>& out,
    bool is_external = false,
    bool filter_pickups = true) {
    if (weapons_dir.empty()) return;

    const std::string dir_label = is_external ? StripTrailingSlash(weapons_dir) : std::string{};
    for (const auto ext : exts) {
        for (const auto& entry : vfs.FindInDirectory(weapons_dir, ext, true)) {
            std::string rel = entry.virtual_path;
            if (rel.starts_with(weapons_dir)) {
                rel.erase(0, weapons_dir.size());
            }
            const std::string stem_lower = util::ToLowerAscii(util::FileStem(entry.virtual_path));
            if (IsAuxiliaryWorldWeaponPart(stem_lower, rel, filter_pickups)) continue;
            if (!seen_paths.insert(entry.virtual_path).second) continue;

            WeaponAttachmentOption opt;
            opt.label = dir_label.empty() ? rel : (rel + " (" + dir_label + ")");
            opt.mesh_path = entry.virtual_path;
            opt.attach_joint = attach_joint;
            opt.sync_with_primary = false;
            out.push_back(RankedWeaponOption{ std::move(opt), is_external });
        }
    }
}

std::vector<WeaponAttachmentOption> FinalizeVWeapList(std::vector<RankedWeaponOption> ranked) {
    std::sort(ranked.begin(), ranked.end(), [](const RankedWeaponOption& a, const RankedWeaponOption& b) {
        if (a.is_external != b.is_external) {
            return !a.is_external; // Локальное оружие модели всегда выше внешних папок
        }
        const int pa = Q2WeaponPriority(util::ToLowerAscii(util::FileStem(a.option.mesh_path)));
        const int pb = Q2WeaponPriority(util::ToLowerAscii(util::FileStem(b.option.mesh_path)));
        if (pa != pb) return pa < pb;
        return a.option.label < b.option.label;
    });

    std::vector<WeaponAttachmentOption> out;
    out.reserve(ranked.size());
    for (auto& r : ranked) {
        out.push_back(std::move(r.option));
    }
    return out;
}

std::vector<WeaponAttachmentOption> FinalizeTagWeaponList(std::vector<RankedWeaponOption> ranked) {
    std::sort(ranked.begin(), ranked.end(), [](const RankedWeaponOption& a, const RankedWeaponOption& b) {
        if (a.is_external != b.is_external) {
            return !a.is_external;
        }
        return a.option.label < b.option.label;
    });

    std::vector<WeaponAttachmentOption> out;
    out.reserve(ranked.size());
    for (auto& r : ranked) {
        out.push_back(std::move(r.option));
    }
    return out;
}

} // namespace

std::vector<WeaponAttachmentOption> WeaponCatalog::FindWeaponsForModel(
    const vfs::VirtualFileSystem& vfs,
    const ModelAsset& primary,
    const ModelAsset* upper) {
    const std::string norm = util::NormalizeVirtualPath(primary.source_virtual_path);
    if (norm.empty() || IsSelfWeaponModel(norm)) {
        return {};
    }

    const std::string dir = util::ParentDir(norm);
    const std::string prefix = util::EnsureTrailingSlash(vfs.FindMountPrefix(norm));
    const auto extra_dirs = ModelLoader::ResolveExternalSearchDirs(vfs, norm);
    std::unordered_set<std::string> seen;
    std::vector<RankedWeaponOption> ranked;

    // 1. Quake II MD2 (players/*/tris.md2, models/dequake/*/tris.md2 и т.д.) -> VWeap из своей и внешних папок
    if (primary.format == ModelFormat::Md2) {
        CollectQ2VWeapInDir(vfs, dir, ".md2", seen, ranked, false);

        // Фоллбэк: если модель открыта с префиксом (напр. q2_classic/players/cyborg/), а w_*.md2 лежат в корневом players/cyborg/
        if (ranked.empty() && !prefix.empty() && dir.starts_with(prefix)) {
            const std::string unprefixed_dir = dir.substr(prefix.size());
            CollectQ2VWeapInDir(vfs, unprefixed_dir, ".md2", seen, ranked, true);
        }

        for (const auto& ext_dir : extra_dirs.weapon_dirs) {
            CollectQ2VWeapInDir(vfs, ext_dir, ".md2", seen, ranked, true);
        }

        return FinalizeVWeapList(std::move(ranked));
    }

    // 2. Quake III (MD3) и RTCW (MDS / MDC) -> внешние папки + мировые модели из models/weapons2/
    if (primary.format == ModelFormat::Md3 ||
        primary.format == ModelFormat::Mds ||
        primary.format == ModelFormat::Mdc) {
        for (const auto& ext_dir : extra_dirs.weapon_dirs) {
            CollectTagWeaponsInDir(vfs, ext_dir, { ".md3", ".mdc" }, "tag_weapon", seen, ranked, true, false);
        }
        CollectTagWeaponsInDir(
            vfs, prefix + "models/weapons2/", { ".md3", ".mdc" }, "tag_weapon", seen, ranked, false, true);
        return FinalizeTagWeaponList(std::move(ranked));
    }

    // 3. MD5 (Quake II Remastered VWeap в players/*/md5/, extra_weapon_dirs или Quake 4 world weapons)
    if (primary.format == ModelFormat::Md5) {
        CollectQ2VWeapInDir(vfs, dir, ".md5mesh", seen, ranked, false);
        if (dir.ends_with("/md5/")) {
            CollectQ2VWeapInDir(vfs, ParentDirOfDir(dir), ".md5mesh", seen, ranked, false);
        }

        // Проверяем синхронные VWeap .md5mesh из внешних каталогов (напр. players/female/md5/ для female_human)
        for (const auto& ext_dir : extra_dirs.weapon_dirs) {
            CollectQ2VWeapInDir(vfs, ext_dir, ".md5mesh", seen, ranked, true);
        }
        if (!ranked.empty()) {
            return FinalizeVWeapList(std::move(ranked));
        }

        // Фоллбэк: если в extra_weapon_dirs лежат VWeap только в .md2 (без .md5mesh)
        for (const auto& ext_dir : extra_dirs.weapon_dirs) {
            CollectQ2VWeapInDir(vfs, ext_dir, ".md2", seen, ranked, true);
        }
        if (!ranked.empty()) {
            return FinalizeVWeapList(std::move(ranked));
        }

        // Для Quake 4 и других скелетных MD5 — ищем кость кисти/оружия
        const std::string joint = upper ? DetectMd5WeaponJoint(*upper) : DetectMd5WeaponJoint(primary);
        if (!joint.empty()) {
            for (const auto& ext_dir : extra_dirs.weapon_dirs) {
                CollectTagWeaponsInDir(vfs, ext_dir, { ".md5mesh", ".md3", ".mdc" }, joint, seen, ranked, true, false);
            }
            CollectTagWeaponsInDir(
                vfs, prefix + "models/weapons/", { ".md5mesh" }, joint, seen, ranked, false, true);
        } else if (!extra_dirs.weapon_dirs.empty()) {
            // Если пользователь явно добавил папку с мировыми моделями оружия, оставляем их доступными
            for (const auto& ext_dir : extra_dirs.weapon_dirs) {
                CollectTagWeaponsInDir(
                    vfs, ext_dir, { ".md5mesh", ".md3", ".mdc" }, "tag_weapon", seen, ranked, true, false);
            }
        }
        return FinalizeTagWeaponList(std::move(ranked));
    }

    // 4. Прочие форматы (IQM / glTF / FBX / OBJ) — только явно указанные extra_weapon_dirs
    if (!extra_dirs.weapon_dirs.empty()) {
        const std::string joint = upper ? DetectMd5WeaponJoint(*upper) : DetectMd5WeaponJoint(primary);
        const std::string attach = joint.empty() ? std::string("tag_weapon") : joint;
        for (const auto& ext_dir : extra_dirs.weapon_dirs) {
            CollectTagWeaponsInDir(
                vfs, ext_dir, { ".md5mesh", ".md3", ".mdc", ".iqm", ".gltf", ".glb" }, attach, seen, ranked, true, false);
        }
        return FinalizeTagWeaponList(std::move(ranked));
    }

    return {};
}

int WeaponCatalog::PickDefaultWeaponIndex(
    const ModelAsset& primary,
    const std::vector<WeaponAttachmentOption>& options) noexcept {
    if (options.empty()) {
        return -1;
    }

    // Для моделей с синхронным VWeap (Q2 players/*/tris.md2, запечённые models/dequake/*/tris.md2)
    // автоматически выбираем приоритетное оружие (список уже отсортирован по Q2WeaponPriority)
    if (options[0].sync_with_primary) {
        return 0;
    }

    // Для Q3 / RTCW / Q4 оставляем в списке все найденные модели, но при открытии не навязываем случайный ствол
    (void)primary;
    return -1;
}

} // namespace dequake::models
