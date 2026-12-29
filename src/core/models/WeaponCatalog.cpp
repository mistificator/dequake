#include "models/WeaponCatalog.hpp"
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

bool IsAuxiliaryWorldWeaponPart(std::string_view stem_lower) noexcept {
    if (stem_lower.empty() || stem_lower.starts_with("v_")) {
        return true;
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

void CollectQ2VWeapInDir(
    const vfs::VirtualFileSystem& vfs,
    const std::string& dir,
    std::string_view ext,
    std::unordered_set<std::string>& seen_paths,
    std::vector<WeaponAttachmentOption>& out) {
    if (dir.empty()) return;

    for (const auto& entry : vfs.FindInDirectory(dir, ext, false)) {
        const std::string stem_lower = util::ToLowerAscii(util::FileStem(entry.virtual_path));
        const bool is_vweap = stem_lower.starts_with("w_") || stem_lower == "weapon";
        if (!is_vweap) continue;
        if (!seen_paths.insert(entry.virtual_path).second) continue;

        WeaponAttachmentOption opt;
        opt.label = PrettyWeaponTitle(stem_lower) + " (" + std::string(util::FileName(entry.virtual_path)) + ")";
        opt.mesh_path = entry.virtual_path;
        opt.attach_joint.clear(); // Q2 VWeap делит систему координат с tris.md2
        opt.sync_with_primary = true;
        out.push_back(std::move(opt));
    }
}

void CollectTagWeaponsInDir(
    const vfs::VirtualFileSystem& vfs,
    const std::string& weapons_dir,
    std::initializer_list<std::string_view> exts,
    const std::string& attach_joint,
    std::unordered_set<std::string>& seen_paths,
    std::vector<WeaponAttachmentOption>& out) {
    if (weapons_dir.empty()) return;

    for (const auto ext : exts) {
        for (const auto& entry : vfs.FindInDirectory(weapons_dir, ext, true)) {
            const std::string stem_lower = util::ToLowerAscii(util::FileStem(entry.virtual_path));
            if (IsAuxiliaryWorldWeaponPart(stem_lower)) continue;
            if (!seen_paths.insert(entry.virtual_path).second) continue;

            // Красивая метка вида "machinegun / machinegun.md3" или "mp40 / mp40_3rd.mdc"
            std::string rel = entry.virtual_path;
            if (rel.starts_with(weapons_dir)) {
                rel.erase(0, weapons_dir.size());
            }

            WeaponAttachmentOption opt;
            opt.label = rel;
            opt.mesh_path = entry.virtual_path;
            opt.attach_joint = attach_joint;
            opt.sync_with_primary = false;
            out.push_back(std::move(opt));
        }
    }
}

} // namespace

std::vector<WeaponAttachmentOption> WeaponCatalog::FindWeaponsForModel(
    const vfs::VirtualFileSystem& vfs,
    const ModelAsset& primary,
    const ModelAsset* upper) {
    std::vector<WeaponAttachmentOption> out;
    const std::string norm = util::NormalizeVirtualPath(primary.source_virtual_path);
    if (norm.empty() || IsSelfWeaponModel(norm)) {
        return out;
    }

    const std::string dir = util::ParentDir(norm);
    const std::string prefix = util::EnsureTrailingSlash(vfs.FindMountPrefix(norm));
    std::unordered_set<std::string> seen;

    // 1. Quake II MD2 (players/*/tris.md2, models/dequake/*/tris.md2 и т.д.) -> VWeap из той же папки
    if (primary.format == ModelFormat::Md2) {
        CollectQ2VWeapInDir(vfs, dir, ".md2", seen, out);

        // Фоллбэк: если модель открыта с префиксом (напр. q2_classic/players/cyborg/), а w_*.md2 лежат в корневом players/cyborg/
        if (out.empty() && !prefix.empty() && dir.starts_with(prefix)) {
            const std::string unprefixed_dir = dir.substr(prefix.size());
            CollectQ2VWeapInDir(vfs, unprefixed_dir, ".md2", seen, out);
        }

        std::sort(out.begin(), out.end(), [](const WeaponAttachmentOption& a, const WeaponAttachmentOption& b) {
            const std::string sa = util::ToLowerAscii(util::FileStem(a.mesh_path));
            const std::string sb = util::ToLowerAscii(util::FileStem(b.mesh_path));
            const int pa = Q2WeaponPriority(sa);
            const int pb = Q2WeaponPriority(sb);
            if (pa != pb) return pa < pb;
            return a.label < b.label;
        });
        return out;
    }

    // 2. Quake III (MD3) и RTCW (MDS / MDC) -> мировые модели из models/weapons2/
    if (primary.format == ModelFormat::Md3 ||
        primary.format == ModelFormat::Mds ||
        primary.format == ModelFormat::Mdc) {
        const std::string weapons_dir = prefix + "models/weapons2/";
        CollectTagWeaponsInDir(vfs, weapons_dir, { ".md3", ".mdc" }, "tag_weapon", seen, out);

        // Приоритет для RTCW: если есть *_3rd.mdc и базовый .md3, держим список отсортированным по пути
        std::sort(out.begin(), out.end(), [](const WeaponAttachmentOption& a, const WeaponAttachmentOption& b) {
            return a.label < b.label;
        });
        return out;
    }

    // 3. MD5 (Quake II Remastered VWeap в players/*/md5/ или Quake 4 world weapons)
    if (primary.format == ModelFormat::Md5) {
        // Сначала проверяем синхронные VWeap рядом с моделью (players/*/md5/w_*.md5mesh или models/dequake/*/weapon.md5mesh)
        CollectQ2VWeapInDir(vfs, dir, ".md5mesh", seen, out);
        if (out.empty() && dir.ends_with("/md5/")) {
            CollectQ2VWeapInDir(vfs, ParentDirOfDir(dir), ".md5mesh", seen, out);
        }
        if (!out.empty()) {
            std::sort(out.begin(), out.end(), [](const WeaponAttachmentOption& a, const WeaponAttachmentOption& b) {
                const int pa = Q2WeaponPriority(util::ToLowerAscii(util::FileStem(a.mesh_path)));
                const int pb = Q2WeaponPriority(util::ToLowerAscii(util::FileStem(b.mesh_path)));
                if (pa != pb) return pa < pb;
                return a.label < b.label;
            });
            return out;
        }

        // Для Quake 4 и других скелетных MD5 — ищем кость кисти/оружия и модели в models/weapons/
        const std::string joint = upper ? DetectMd5WeaponJoint(*upper) : DetectMd5WeaponJoint(primary);
        const std::string attach = joint.empty() ? std::string("tag_weapon") : joint;
        CollectTagWeaponsInDir(vfs, prefix + "models/weapons/", { ".md5mesh" }, attach, seen, out);
        std::sort(out.begin(), out.end(), [](const WeaponAttachmentOption& a, const WeaponAttachmentOption& b) {
            return a.label < b.label;
        });
    }

    return out;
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