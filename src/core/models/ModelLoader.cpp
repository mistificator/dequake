#include "models/ModelLoader.hpp"
#include "models/AssimpModelLoader.hpp"
#include "models/IqmLoader.hpp"
#include "models/Md2Loader.hpp"
#include "models/Md3Loader.hpp"
#include "models/MdcLoader.hpp"
#include "models/MdsLoader.hpp"
#include "models/PlayerModelCatalog.hpp"
#include "models/Q3AnimConfig.hpp"
#include "textures/Q4MaterialTable.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_set>

#include <glm/common.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

namespace dequake::models {

namespace {

std::filesystem::path Utf8ToPath(std::string_view utf8) {
    if (utf8.empty()) return {};
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

bool IsAuxiliarySkinTextureStem(std::string_view stem, bool allow_weapon_stems) noexcept {
    if (stem.empty() || stem.ends_with("_i")) {
        return true;
    }
    if (!allow_weapon_stems && (stem == "weapon" || stem.starts_with("w_"))) {
        return true;
    }
    if (stem.starts_with("ctf_")) {
        return false;
    }

    static constexpr std::array<std::string_view, 21> kAuxSuffixes = {
        "_bump", "_norm", "_normal", "_nrm",
        "_rough", "_roughness", "_metal", "_metallic",
        "_glow", "_light", "_emissive", "_spec", "_specular",
        "_local", "_height", "_ao", "_orm", "_mask", "_n", "_m", "_s"
    };
    for (const auto suf : kAuxSuffixes) {
        if (stem.ends_with(suf)) {
            return true;
        }
    }
    if (stem.ends_with("_l") && stem != "ctf_l") {
        return true;
    }
    return false;
}

int TextureFormatPriority(std::string_view virtual_path) noexcept {
    const std::string lower = util::ToLowerAscii(virtual_path);
    if (lower.ends_with(".png")) return 5;
    if (lower.ends_with(".tga")) return 4;
    if (lower.ends_with(".jpg") || lower.ends_with(".jpeg")) return 3;
    if (lower.ends_with(".dds")) return 2;
    if (lower.ends_with(".pcx")) return 1;
    return 0;
}

std::string ParentDirectoryOfDir(std::string_view dir_with_slash) {
    if (dir_with_slash.empty()) {
        return {};
    }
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

bool IsMd5Subdir(std::string_view dir_with_slash) noexcept {
    return dir_with_slash == "md5/" || dir_with_slash.ends_with("/md5/");
}

std::string DefaultManifestVirtualPath(std::string_view model_virtual_path) {
    const std::string norm = util::NormalizeVirtualPath(model_virtual_path);
    const std::string dir = util::ParentDir(norm);
    if (IsMd5Subdir(dir)) {
        const std::string parent = ParentDirectoryOfDir(dir);
        if (!parent.empty()) {
            return parent + "actor.dqmodel.json";
        }
    }
    return dir + "actor.dqmodel.json";
}

bool IsPlayerModelDirectory(std::string_view dir_with_slash) noexcept {
    return dir_with_slash.starts_with("players/") ||
           dir_with_slash.find("/players/") != std::string_view::npos;
}

bool IsCanonicalSkinStem(std::string_view stem) noexcept {
    return stem == "skin" ||
           stem == "skin0" ||
           stem == "skin1" ||
           stem == "i_skin" ||
           stem == "tris" ||
           stem.starts_with("skin_");
}

// Убирает суффикс _d (который Assimp дописывает к шейдерам MD5) и служебные расширения вроде .msh
std::string CleanMd5MaterialStem(std::string_view raw_path_or_name) {
    std::string s = util::ToLowerAscii(util::FileStem(raw_path_or_name));
    if (s.size() > 2U && s.ends_with("_d")) {
        s.resize(s.size() - 2U);
    }
    for (const std::string_view extra : { ".msh", ".pcx", ".png", ".tga", ".jpg", ".dds" }) {
        if (s.size() > extra.size() && s.ends_with(extra)) {
            s.resize(s.size() - extra.size());
        }
    }
    return s;
}

void TryAssignFallbackMd2Skin(const vfs::VirtualFileSystem& vfs, ModelAsset& asset) {
    if (asset.materials.empty()) {
        return;
    }
    for (const auto& mat : asset.materials) {
        if (!mat.diffuse_texture_path.empty()) {
            return;
        }
    }

    const std::string fallback =
        PlayerModelCatalog::FindSkinTexturePath(vfs, asset.source_virtual_path);
    if (!fallback.empty()) {
        asset.materials[0].diffuse_texture_path = fallback;
    }
}

bool HasDirectTextureInVfs(
    const vfs::VirtualFileSystem& vfs,
    std::string_view base_prefix,
    std::string_view model_dir,
    std::string_view raw_tex_path) {
    const std::string norm = util::NormalizeVirtualPath(raw_tex_path);
    if (norm.empty()) {
        return false;
    }

    auto exists_with_any_ext = [&](const std::string& p) -> bool {
        if (p.empty()) return false;
        if (vfs.Exists(p)) return true;
        const std::size_t dot = p.rfind('.');
        const std::size_t slash = p.rfind('/');
        const std::string stem = (dot != std::string::npos && (slash == std::string::npos || dot > slash))
                                     ? p.substr(0, dot)
                                     : p;
        static constexpr std::array<std::string_view, 5> kExts = { ".png", ".tga", ".jpg", ".dds", ".pcx" };
        for (const auto ext : kExts) {
            if (vfs.Exists(stem + std::string(ext))) {
                return true;
            }
        }
        if (stem.size() > 2U && stem.ends_with("_d")) {
            const std::string no_d = stem.substr(0, stem.size() - 2U);
            for (const auto ext : kExts) {
                if (vfs.Exists(no_d + std::string(ext))) {
                    return true;
                }
            }
        }
        return false;
    };

    if (!model_dir.empty() && exists_with_any_ext(std::string(model_dir) + norm)) return true;
    if (exists_with_any_ext(norm)) return true;
    if (!base_prefix.empty() && !norm.starts_with(base_prefix) &&
        exists_with_any_ext(std::string(base_prefix) + norm)) {
        return true;
    }
    return false;
}

std::string FindTextureByStemInDir(
    const vfs::VirtualFileSystem& vfs,
    std::string_view dir,
    std::string_view target_stem) {
    if (dir.empty() || target_stem.empty()) {
        return {};
    }
    static constexpr std::array<std::string_view, 6> kExts = { ".png", ".tga", ".jpg", ".jpeg", ".dds", ".pcx" };
    for (const auto ext : kExts) {
        const std::string cand = std::string(dir) + std::string(target_stem) + std::string(ext);
        if (vfs.Exists(cand)) {
            return cand;
        }
    }
    return {};
}

// Собирает diffuse-скины непосредственно в папке dir (без подпапок), отбрасывая _glow/_norm/_bump и т.д.
std::map<std::string, std::string> CollectDiffuseTexturesInDir(
    const vfs::VirtualFileSystem& vfs,
    std::string_view dir,
    bool allow_weapon_stems) {
    std::map<std::string, std::string> by_stem;
    if (dir.empty()) {
        return by_stem;
    }

    static constexpr std::array<std::string_view, 6> kExts = { ".png", ".tga", ".jpg", ".jpeg", ".dds", ".pcx" };
    for (const auto ext : kExts) {
        for (const auto& entry : vfs.FindInDirectory(dir, ext, false)) {
            const std::string stem = util::ToLowerAscii(util::FileStem(entry.virtual_path));
            if (stem.empty() || IsAuxiliarySkinTextureStem(stem, allow_weapon_stems)) {
                continue;
            }
            const auto it = by_stem.find(stem);
            if (it == by_stem.end() ||
                TextureFormatPriority(entry.virtual_path) > TextureFormatPriority(it->second)) {
                by_stem[stem] = entry.virtual_path;
            }
        }
    }
    return by_stem;
}

std::string PickBestDiffuseFromMap(
    const std::map<std::string, std::string>& by_stem,
    const std::vector<std::string>& preferred_stems) {
    if (by_stem.empty()) {
        return {};
    }

    for (const auto& pref : preferred_stems) {
        if (pref.empty()) continue;
        if (const auto it = by_stem.find(pref); it != by_stem.end()) {
            return it->second;
        }
    }

    std::string best_path;
    int best_score = -100000;
    for (const auto& [stem, vpath] : by_stem) {
        int score = TextureFormatPriority(vpath) * 10;
        if (stem == "skin") {
            score += 500;
        } else if (stem == "skin1" || stem == "skin0") {
            score += 450;
        } else if (stem == "i_skin") {
            score += 420;
        } else if (stem.starts_with("skin")) {
            score += 350;
        } else if (stem == "tris") {
            score += 200;
        }

        if (stem.find("pain") != std::string::npos ||
            stem.find("dmg") != std::string::npos ||
            stem.find("damage") != std::string::npos ||
            stem.find("dead") != std::string::npos) {
            score -= 250;
        }

        if (score > best_score || (score == best_score && vpath < best_path)) {
            best_score = score;
            best_path = vpath;
        }
    }
    return best_path;
}

glm::vec3 SampleVecKeys(const std::vector<VecKey>& keys, double t) noexcept {
    if (keys.empty()) return glm::vec3(0.0f);
    if (keys.size() == 1U || t <= keys.front().time) return keys.front().value;
    if (t >= keys.back().time) return keys.back().value;

    const auto it = std::upper_bound(
        keys.begin(), keys.end(), t,
        [](double val, const VecKey& k) { return val < k.time; });
    const auto& k1 = *it;
    const auto& k0 = *(it - 1);
    const double dt = k1.time - k0.time;
    const float alpha = (dt > 1e-7) ? static_cast<float>((t - k0.time) / dt) : 0.0f;
    return glm::mix(k0.value, k1.value, std::clamp(alpha, 0.0f, 1.0f));
}

glm::quat SampleQuatKeys(const std::vector<QuatKey>& keys, double t) noexcept {
    if (keys.empty()) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    if (keys.size() == 1U || t <= keys.front().time) return glm::normalize(keys.front().value);
    if (t >= keys.back().time) return glm::normalize(keys.back().value);

    const auto it = std::upper_bound(
        keys.begin(), keys.end(), t,
        [](double val, const QuatKey& k) { return val < k.time; });
    const auto& k1 = *it;
    const auto& k0 = *(it - 1);
    const double dt = k1.time - k0.time;
    const float alpha = (dt > 1e-7) ? static_cast<float>((t - k0.time) / dt) : 0.0f;
    return glm::normalize(glm::slerp(
        glm::normalize(k0.value), glm::normalize(k1.value), std::clamp(alpha, 0.0f, 1.0f)));
}

std::vector<VecKey> SliceVecKeys(const std::vector<VecKey>& keys, double t0, double t1) {
    std::vector<VecKey> out;
    if (keys.empty()) {
        return out;
    }
    if (keys.size() == 1U) {
        out.push_back(VecKey{ 0.0, keys.front().value });
        return out;
    }

    constexpr double kEps = 1e-4;
    for (const auto& k : keys) {
        if (k.time >= t0 - kEps && k.time <= t1 + kEps) {
            out.push_back(VecKey{ std::max(0.0, k.time - t0), k.value });
        }
    }

    if (out.empty() || out.front().time > kEps) {
        out.insert(out.begin(), VecKey{ 0.0, SampleVecKeys(keys, t0) });
    }
    const double dur = std::max(0.0, t1 - t0);
    if (dur > kEps && (out.back().time + kEps < dur)) {
        out.push_back(VecKey{ dur, SampleVecKeys(keys, t1) });
    }
    return out;
}

std::vector<QuatKey> SliceQuatKeys(const std::vector<QuatKey>& keys, double t0, double t1) {
    std::vector<QuatKey> out;
    if (keys.empty()) {
        return out;
    }
    if (keys.size() == 1U) {
        out.push_back(QuatKey{ 0.0, keys.front().value });
        return out;
    }

    constexpr double kEps = 1e-4;
    for (const auto& k : keys) {
        if (k.time >= t0 - kEps && k.time <= t1 + kEps) {
            out.push_back(QuatKey{ std::max(0.0, k.time - t0), k.value });
        }
    }

    if (out.empty() || out.front().time > kEps) {
        out.insert(out.begin(), QuatKey{ 0.0, SampleQuatKeys(keys, t0) });
    }
    const double dur = std::max(0.0, t1 - t0);
    if (dur > kEps && (out.back().time + kEps < dur)) {
        out.push_back(QuatKey{ dur, SampleQuatKeys(keys, t1) });
    }
    return out;
}

AnimationClip SliceSkeletalClip(
    const AnimationClip& src,
    std::string name,
    std::uint32_t start_frame,
    std::uint32_t frame_count,
    double max_src_tick,
    double target_tps) {
    const double t0 = std::clamp(static_cast<double>(start_frame), 0.0, max_src_tick);
    const std::uint32_t last_frame = (frame_count > 0U) ? (start_frame + frame_count - 1U) : start_frame;
    const double t1 = std::clamp(static_cast<double>(last_frame), t0, max_src_tick);

    AnimationClip clip;
    clip.name = std::move(name);
    clip.kind = AnimationKind::Skeletal;
    clip.start_frame = start_frame;
    clip.frame_count = frame_count;
    clip.ticks_per_second = (target_tps > 1e-4) ? target_tps : 10.0;
    clip.duration_ticks = std::max(0.0, t1 - t0);
    clip.channels.reserve(src.channels.size());

    for (const auto& ch : src.channels) {
        NodeAnimChannel sliced;
        sliced.node_name = ch.node_name;
        sliced.position_keys = SliceVecKeys(ch.position_keys, t0, t1);
        sliced.rotation_keys = SliceQuatKeys(ch.rotation_keys, t0, t1);
        sliced.scale_keys = SliceVecKeys(ch.scale_keys, t0, t1);
        clip.channels.push_back(std::move(sliced));
    }

    return clip;
}

struct FrameRangeSpec {
    std::string name;
    std::uint32_t start_frame = 0;
    std::uint32_t frame_count = 0;
    double tps = 10.0;
};

std::vector<FrameRangeSpec> CanonicalQ2PlayerRanges() {
    return {
        { "stand",   0,  40, 10.0 },
        { "run",     40,  6, 10.0 },
        { "attack",  46,  8, 10.0 },
        { "pain1",   54,  4, 10.0 },
        { "pain2",   58,  4, 10.0 },
        { "pain3",   62,  4, 10.0 },
        { "jump",    66,  6, 10.0 },
        { "flip",    72, 12, 10.0 },
        { "salute",  84, 11, 10.0 },
        { "taunt",   95, 17, 10.0 },
        { "wave",   112, 11, 10.0 },
        { "point",  123, 12, 10.0 },
        { "crstnd", 135, 19, 10.0 },
        { "crwalk", 154,  6, 10.0 },
        { "crattak",160,  9, 10.0 },
        { "crpain", 169,  4, 10.0 },
        { "crdeath",173,  5, 10.0 },
        { "death1", 178,  6, 10.0 },
        { "death2", 184,  6, 10.0 },
        { "death3", 190,  8, 10.0 }
    };
}

void ApplyQ2RemasterMd5Fixups(
    const vfs::VirtualFileSystem& vfs,
    ModelAsset& asset,
    const ModelLoadOptions& options) {
    if (asset.format != ModelFormat::Md5) {
        return;
    }

    const std::string norm = util::NormalizeVirtualPath(asset.source_virtual_path);
    const std::string dir = util::ParentDir(norm);
    if (!IsMd5Subdir(dir)) {
        return;
    }

    const std::string parent_dir = ParentDirectoryOfDir(dir);
    if (parent_dir.empty()) {
        return;
    }

    const std::string stem = util::ToLowerAscii(util::FileStem(norm));
    const bool is_weapon = (stem == "weapon" || stem.starts_with("w_") || stem.starts_with("a_"));
    const bool is_player_dir = IsPlayerModelDirectory(parent_dir);
    const std::string prefix = options.base_prefix.empty()
                                   ? vfs.FindMountPrefix(norm)
                                   : util::EnsureTrailingSlash(options.base_prefix);

    std::string companion_md2_path;
    const std::string direct_md2 = parent_dir + stem + ".md2";
    if (vfs.Exists(direct_md2)) {
        companion_md2_path = direct_md2;
    } else if (!prefix.empty() && parent_dir.starts_with(prefix)) {
        const std::string unprefixed = parent_dir.substr(prefix.size()) + stem + ".md2";
        if (vfs.Exists(unprefixed)) {
            companion_md2_path = unprefixed;
        }
    }

    std::optional<ModelAsset> companion_md2;
    if (!companion_md2_path.empty()) {
        try {
            ModelAsset md2 = Md2Loader::LoadFromVfs(vfs, companion_md2_path);
            if (!is_weapon) {
                TryAssignFallbackMd2Skin(vfs, md2);
            }
            companion_md2 = std::move(md2);
        } catch (...) {}
    }

    std::string companion_skin_raw;
    std::string companion_skin_stem;
    if (companion_md2 && !companion_md2->materials.empty() &&
        !companion_md2->materials[0].diffuse_texture_path.empty()) {
        companion_skin_raw = companion_md2->materials[0].diffuse_texture_path;
        companion_skin_stem = util::ToLowerAscii(util::FileStem(companion_skin_raw));
    }

    // 1. В Quake II Remastered переработанные MD5-монстры хранят свои переразвёрнутые .png
    // прямо в папке .../md5/ (напр. boss1/md5/skin.png 512x1024). Они имеют приоритет
    // над старыми .pcx из родительской папки ../.
    // При этом в общей папке players/<model>/md5/ могут лежать модели разных объектов
    // (tris, w_*, flag1), поэтому для players/ не заменяем скин модели случайным файлом другого объекта.
    const auto local_md5_skins = CollectDiffuseTexturesInDir(vfs, dir, is_weapon);
    const bool has_local_md5_skins = !local_md5_skins.empty();

    std::string parent_fallback_skin;
    if (is_weapon) {
        parent_fallback_skin = FindTextureByStemInDir(vfs, parent_dir, stem);
        if (parent_fallback_skin.empty() && !companion_skin_stem.empty()) {
            parent_fallback_skin = FindTextureByStemInDir(vfs, parent_dir, companion_skin_stem);
        }
        if (parent_fallback_skin.empty()) {
            parent_fallback_skin = FindTextureByStemInDir(vfs, parent_dir, "weapon");
        }
        if (parent_fallback_skin.empty() && !companion_skin_raw.empty()) {
            parent_fallback_skin = companion_skin_raw;
        }
    } else {
        if (!companion_skin_stem.empty()) {
            parent_fallback_skin = FindTextureByStemInDir(vfs, parent_dir, companion_skin_stem);
        }
        if (parent_fallback_skin.empty() && !companion_skin_raw.empty()) {
            parent_fallback_skin = companion_skin_raw;
        }
        if (parent_fallback_skin.empty()) {
            parent_fallback_skin = PlayerModelCatalog::FindSkinTexturePath(vfs, parent_dir + "tris.md2");
        }
    }

    std::optional<ModelSearchDirs> cached_extra_dirs;
    auto get_extra_dirs = [&]() -> const ModelSearchDirs& {
        if (!cached_extra_dirs) {
            cached_extra_dirs = ModelLoader::ResolveExternalSearchDirs(vfs, norm);
        }
        return *cached_extra_dirs;
    };

    for (auto& mat : asset.materials) {
        const std::string lower_name = util::ToLowerAscii(mat.name);
        const std::string lower_tex = util::ToLowerAscii(mat.diffuse_texture_path);
        if (textures::Q4MaterialTable::IsKnownInvisibleName(lower_name) ||
            textures::Q4MaterialTable::IsKnownInvisibleName(lower_tex)) {
            continue;
        }

        const std::string stem_from_tex = CleanMd5MaterialStem(mat.diffuse_texture_path);
        const std::string stem_from_name = CleanMd5MaterialStem(mat.name);

        // Приоритет А: точное совпадение в самой папке .../md5/
        std::vector<std::string> exact_md5_stems = {
            stem_from_tex, stem_from_name, companion_skin_stem, stem
        };
        if (is_weapon) {
            exact_md5_stems.push_back("weapon");
        }

        std::string hit_dir;
        for (const auto& cand_stem : exact_md5_stems) {
            if (cand_stem.empty()) continue;
            hit_dir = FindTextureByStemInDir(vfs, dir, cand_stem);
            if (!hit_dir.empty()) {
                break;
            }
        }
        if (!hit_dir.empty()) {
            mat.diffuse_texture_path = hit_dir;
            continue;
        }

        // Приоритет Б: собственные текстуры в .../md5/
        // Для монстров/пропсов берём лучший локальный скин; для players/ — только каноничный скин (skin*/tris)
        if (has_local_md5_skins) {
            if (!is_player_dir) {
                const std::string best_local = PickBestDiffuseFromMap(
                    local_md5_skins, { stem_from_tex, stem_from_name, companion_skin_stem, stem });
                if (!best_local.empty()) {
                    mat.diffuse_texture_path = best_local;
                    continue;
                }
            } else {
                std::map<std::string, std::string> canonical_local;
                for (const auto& [k, v] : local_md5_skins) {
                    if (IsCanonicalSkinStem(k)) {
                        canonical_local.emplace(k, v);
                    }
                }
                if (!canonical_local.empty()) {
                    mat.diffuse_texture_path = PickBestDiffuseFromMap(canonical_local, {});
                    continue;
                }
            }
        }

        // Приоритет В: в .../md5/ нет текстуры для этой модели — ищем прямой путь или родительскую папку ../
        if (HasDirectTextureInVfs(vfs, prefix, dir, mat.diffuse_texture_path)) {
            continue;
        }

        std::string hit_parent = FindTextureByStemInDir(vfs, parent_dir, stem_from_tex);
        if (hit_parent.empty() && stem_from_name != stem_from_tex) {
            hit_parent = FindTextureByStemInDir(vfs, parent_dir, stem_from_name);
        }
        if (!hit_parent.empty()) {
            mat.diffuse_texture_path = hit_parent;
        } else if (!parent_fallback_skin.empty()) {
            mat.diffuse_texture_path = parent_fallback_skin;
        } else {
            // Приоритет Г: пробуем внешние каталоги поиска скинов (extra_skin_dirs)
            std::string hit_extra;
            for (const auto& ext_dir : get_extra_dirs().skin_dirs) {
                for (const auto& cand_stem : exact_md5_stems) {
                    if (cand_stem.empty()) continue;
                    hit_extra = FindTextureByStemInDir(vfs, ext_dir, cand_stem);
                    if (!hit_extra.empty()) break;
                }
                if (!hit_extra.empty()) break;
            }
            if (!hit_extra.empty()) {
                mat.diffuse_texture_path = hit_extra;
            } else if (has_local_md5_skins) {
                const std::string fallback_local = PickBestDiffuseFromMap(local_md5_skins, {});
                if (!fallback_local.empty()) {
                    mat.diffuse_texture_path = fallback_local;
                }
            }
        }
    }

    // 2. Автоматическая нарезка единого .md5anim на именованные клипы по парному .md2
    if (!options.md5anim_override_path.empty() || asset.animations.size() != 1U) {
        return;
    }

    const AnimationClip& src = asset.animations[0];
    if (src.kind != AnimationKind::Skeletal || src.channels.empty() || src.duration_ticks < 2.0) {
        return;
    }

    std::vector<FrameRangeSpec> specs;
    if (companion_md2 && companion_md2->animations.size() > 1U) {
        specs.reserve(companion_md2->animations.size());
        for (const auto& c : companion_md2->animations) {
            if (c.frame_count > 0U) {
                specs.push_back(FrameRangeSpec{
                    c.name,
                    c.start_frame,
                    c.frame_count,
                    (c.ticks_per_second > 1e-4) ? c.ticks_per_second : 10.0
                });
            }
        }
    } else if (is_player_dir &&
               util::EqualsIgnoreCase(stem, "tris") &&
               src.duration_ticks >= 190.0) {
        specs = CanonicalQ2PlayerRanges();
    }

    if (specs.size() <= 1U) {
        return;
    }

    double max_src_tick = src.duration_ticks;
    for (const auto& ch : src.channels) {
        if (!ch.position_keys.empty()) max_src_tick = std::max(max_src_tick, ch.position_keys.back().time);
        if (!ch.rotation_keys.empty()) max_src_tick = std::max(max_src_tick, ch.rotation_keys.back().time);
    }

    std::vector<AnimationClip> sliced_list;
    sliced_list.reserve(specs.size() + 1U);

    for (const auto& sp : specs) {
        if (static_cast<double>(sp.start_frame) > max_src_tick + 0.5) {
            continue;
        }
        sliced_list.push_back(
            SliceSkeletalClip(src, sp.name, sp.start_frame, sp.frame_count, max_src_tick, sp.tps));
    }

    if (!sliced_list.empty()) {
        AnimationClip all_clip = src;
        all_clip.name = "all_frames";
        all_clip.ticks_per_second = 10.0;
        sliced_list.push_back(std::move(all_clip));
        asset.animations = std::move(sliced_list);
    }
}

void AppendUniqueDir(
    std::vector<std::string>& out,
    std::unordered_set<std::string>& seen_lower,
    std::string_view raw_dir,
    std::string_view exclude_dir = {}) {
    std::string d = util::EnsureTrailingSlash(util::NormalizeVirtualPath(raw_dir));
    if (d.empty()) {
        return;
    }
    const std::string low = util::ToLowerAscii(d);
    if (!exclude_dir.empty() && low == util::ToLowerAscii(exclude_dir)) {
        return;
    }
    if (seen_lower.insert(low).second) {
        out.push_back(std::move(d));
    }
}

void AppendSourceModelDirs(
    std::string_view source_model_vpath,
    std::string_view current_dir,
    bool current_is_md5,
    bool want_skins,
    bool want_weapons,
    ModelSearchDirs& out,
    std::unordered_set<std::string>& seen_skins,
    std::unordered_set<std::string>& seen_weapons) {
    const std::string src_norm = util::NormalizeVirtualPath(source_model_vpath);
    const std::string src_dir = util::ParentDir(src_norm);
    if (src_dir.empty()) {
        return;
    }

    const bool src_in_md5 = IsMd5Subdir(src_dir);
    const std::string src_parent = src_in_md5 ? ParentDirectoryOfDir(src_dir) : std::string{};

    if (want_skins) {
        AppendUniqueDir(out.skin_dirs, seen_skins, src_dir, current_dir);
        if (!src_parent.empty()) {
            AppendUniqueDir(out.skin_dirs, seen_skins, src_parent, current_dir);
        }
    }
    if (want_weapons) {
        if (current_is_md5 && !src_in_md5) {
            AppendUniqueDir(out.weapon_dirs, seen_weapons, src_dir + "md5/", current_dir);
        }
        AppendUniqueDir(out.weapon_dirs, seen_weapons, src_dir, current_dir);
        if (!src_parent.empty()) {
            AppendUniqueDir(out.weapon_dirs, seen_weapons, src_parent, current_dir);
        }
    }
}

} // namespace

std::string ModelLoader::ResolveManifestVirtualPath(
    const vfs::VirtualFileSystem& vfs,
    std::string_view model_virtual_path) {
    const std::string norm = util::NormalizeVirtualPath(model_virtual_path);
    const std::string dir = util::ParentDir(norm);
    const std::string in_dir = dir + "actor.dqmodel.json";
    if (vfs.Exists(in_dir)) {
        return in_dir;
    }
    if (IsMd5Subdir(dir)) {
        const std::string parent = ParentDirectoryOfDir(dir);
        if (!parent.empty()) {
            return parent + "actor.dqmodel.json";
        }
    }
    return in_dir;
}

ModelSearchDirs ModelLoader::ResolveExternalSearchDirs(
    const vfs::VirtualFileSystem& vfs,
    std::string_view model_virtual_path) {
    ModelSearchDirs result;
    const std::string norm = util::NormalizeVirtualPath(model_virtual_path);
    if (norm.empty()) {
        return result;
    }

    const std::string dir = util::ParentDir(norm);
    const bool in_md5 = IsMd5Subdir(dir);
    const std::string parent_dir = in_md5 ? ParentDirectoryOfDir(dir) : std::string{};
    const bool current_is_md5 = util::ToLowerAscii(norm).ends_with(".md5mesh") || in_md5;

    std::unordered_set<std::string> seen_skins;
    std::unordered_set<std::string> seen_weapons;

    bool has_explicit_skin_dirs = false;
    bool has_explicit_weapon_dirs = false;

    auto read_dir_array = [&](const nlohmann::json& obj,
                              const char* key,
                              std::vector<std::string>& dst,
                              std::unordered_set<std::string>& seen) -> bool {
        if (!obj.contains(key) || !obj[key].is_array()) {
            return false;
        }
        for (const auto& item : obj[key]) {
            if (item.is_string()) {
                AppendUniqueDir(dst, seen, item.get<std::string>(), dir);
            }
        }
        return true;
    };

    // 1. Явные настройки и source_model из actor.dqmodel.json
    const std::string manifest_vpath = ResolveManifestVirtualPath(vfs, norm);
    if (const auto txt = vfs.ReadText(manifest_vpath)) {
        const auto root = nlohmann::json::parse(*txt, nullptr, false);
        if (!root.is_discarded() && root.is_object()) {
            has_explicit_skin_dirs = read_dir_array(root, "extra_skin_dirs", result.skin_dirs, seen_skins);
            has_explicit_weapon_dirs = read_dir_array(root, "extra_weapon_dirs", result.weapon_dirs, seen_weapons);

            if (!has_explicit_skin_dirs || !has_explicit_weapon_dirs) {
                if (root.contains("source_model") && root["source_model"].is_string()) {
                    AppendSourceModelDirs(
                        root["source_model"].get<std::string>(),
                        dir,
                        current_is_md5,
                        !has_explicit_skin_dirs,
                        !has_explicit_weapon_dirs,
                        result,
                        seen_skins,
                        seen_weapons);
                }
                if (!has_explicit_weapon_dirs &&
                    root.contains("source_weapon") && root["source_weapon"].is_string()) {
                    const std::string wep_dir = util::ParentDir(
                        util::NormalizeVirtualPath(root["source_weapon"].get<std::string>()));
                    AppendUniqueDir(result.weapon_dirs, seen_weapons, wep_dir, dir);
                }
            }
        }
    }

    // 2. Фоллбэк для ранее запечённых моделей (напр. female_human):
    //    читаем исходные папки из парного *.dqrecipe.json рядом с моделью или в ../
    if (!has_explicit_skin_dirs || !has_explicit_weapon_dirs) {
        std::vector<std::string> meta_dirs;
        if (!dir.empty()) meta_dirs.push_back(dir);
        if (!parent_dir.empty()) meta_dirs.push_back(parent_dir);

        bool recipe_applied = false;
        for (const auto& mdir : meta_dirs) {
            if (recipe_applied) break;
            for (const auto& entry : vfs.FindInDirectory(mdir, ".json", false)) {
                if (!util::ToLowerAscii(entry.virtual_path).ends_with(".dqrecipe.json")) {
                    continue;
                }
                const auto txt = vfs.ReadText(entry.virtual_path);
                if (!txt) continue;
                const auto root = nlohmann::json::parse(*txt, nullptr, false);
                if (root.is_discarded() || !root.is_object()) continue;

                if (!has_explicit_skin_dirs) {
                    has_explicit_skin_dirs = read_dir_array(root, "extra_skin_dirs", result.skin_dirs, seen_skins);
                }
                if (!has_explicit_weapon_dirs) {
                    has_explicit_weapon_dirs = read_dir_array(root, "extra_weapon_dirs", result.weapon_dirs, seen_weapons);
                }

                if (root.contains("slots") && root["slots"].is_object()) {
                    const auto& sl = root["slots"];
                    const std::string primary = sl.value("primary", std::string{});
                    const std::string upper = sl.value("upper", std::string{});
                    const std::string head = sl.value("head", std::string{});
                    const std::string weapon = sl.value("weapon", std::string{});
                    const bool single_body_bake = upper.empty() && head.empty();

                    if (!primary.empty()) {
                        AppendSourceModelDirs(
                            primary,
                            dir,
                            current_is_md5,
                            !has_explicit_skin_dirs && single_body_bake,
                            !has_explicit_weapon_dirs,
                            result,
                            seen_skins,
                            seen_weapons);
                        recipe_applied = true;
                    }
                    if (!has_explicit_weapon_dirs && !weapon.empty()) {
                        const std::string wep_dir = util::ParentDir(util::NormalizeVirtualPath(weapon));
                        AppendUniqueDir(result.weapon_dirs, seen_weapons, wep_dir, dir);
                        recipe_applied = true;
                    }
                }
                if (recipe_applied || (has_explicit_skin_dirs && has_explicit_weapon_dirs)) {
                    break;
                }
            }
        }
    }

    return result;
}

bool ModelLoader::SaveExternalSearchDirs(
    const std::filesystem::path& workspace_output_dir,
    std::string_view model_virtual_path,
    const ModelSearchDirs& dirs,
    const vfs::VirtualFileSystem* vfs,
    std::string* out_error) {
    if (workspace_output_dir.empty()) {
        if (out_error) *out_error = "Workspace output directory is empty.";
        return false;
    }

    const std::string norm = util::NormalizeVirtualPath(model_virtual_path);
    if (norm.empty()) {
        if (out_error) *out_error = "Model virtual path is empty.";
        return false;
    }

    const std::string manifest_vpath = vfs
                                           ? ResolveManifestVirtualPath(*vfs, norm)
                                           : DefaultManifestVirtualPath(norm);
    const std::filesystem::path out_path = workspace_output_dir / Utf8ToPath(manifest_vpath);

    nlohmann::json root = nlohmann::json::object();
    if (util::IsExistingRegularFile(out_path)) {
        std::ifstream in(out_path, std::ios::binary);
        if (in.is_open()) {
            std::ostringstream ss;
            ss << in.rdbuf();
            auto parsed = nlohmann::json::parse(ss.str(), nullptr, false);
            if (!parsed.is_discarded() && parsed.is_object()) {
                root = std::move(parsed);
            }
        }
    } else if (vfs) {
        if (const auto txt = vfs->ReadText(manifest_vpath)) {
            auto parsed = nlohmann::json::parse(*txt, nullptr, false);
            if (!parsed.is_discarded() && parsed.is_object()) {
                root = std::move(parsed);
            }
        }
    }

    auto normalize_list = [](const std::vector<std::string>& raw_list) {
        std::vector<std::string> clean;
        std::unordered_set<std::string> seen;
        for (const auto& item : raw_list) {
            std::string d = util::EnsureTrailingSlash(util::NormalizeVirtualPath(item));
            if (!d.empty() && seen.insert(util::ToLowerAscii(d)).second) {
                clean.push_back(std::move(d));
            }
        }
        return clean;
    };

    root["extra_skin_dirs"] = normalize_list(dirs.skin_dirs);
    root["extra_weapon_dirs"] = normalize_list(dirs.weapon_dirs);

    std::error_code ec;
    if (out_path.has_parent_path()) {
        std::filesystem::create_directories(out_path.parent_path(), ec);
    }

    std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        if (out_error) *out_error = "Failed to open manifest for writing: " + util::PathToUtf8(out_path);
        return false;
    }

    const std::string text = root.dump(2) + "\n";
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!out.good()) {
        if (out_error) *out_error = "Failed to write manifest: " + util::PathToUtf8(out_path);
        return false;
    }
    return true;
}

ModelAsset ModelLoader::LoadFromVfs(
    const vfs::VirtualFileSystem& vfs,
    std::string_view virtual_path,
    const ModelLoadOptions& options) {
    const std::string norm = util::NormalizeVirtualPath(virtual_path);
    const ModelFormat fmt = AssimpModelLoader::DetectFormatFromPath(norm);

    if (fmt == ModelFormat::Md2) {
        ModelAsset asset = Md2Loader::LoadFromVfs(vfs, norm);
        TryAssignFallbackMd2Skin(vfs, asset);
        return asset;
    }

    if (fmt == ModelFormat::Md3) {
        ModelAsset asset = Md3Loader::LoadFromVfs(vfs, norm);

        if (options.apply_default_q3_skin) {
            const auto skins = Q3SkinParser::FindSkinsForModel(vfs, norm);
            if (!skins.empty()) {
                if (const auto skin_map = Q3SkinParser::LoadFromVfs(vfs, skins[0].virtual_path)) {
                    ApplyQ3Skin(asset, *skin_map);
                }
            }
        }

        if (options.apply_q3_anim_cfg && asset.HasMorphFrames()) {
            const Q3ModelPart part = Q3AnimConfig::DetectPartFromPath(norm);
            if (part == Q3ModelPart::Lower || part == Q3ModelPart::Upper) {
                if (const auto anim_cfg = Q3AnimConfig::LoadForModel(vfs, norm)) {
                    const std::size_t total_frames = asset.meshes[0].morph_frames.size();
                    auto named_clips = anim_cfg->BuildClipsForPart(part, total_frames);
                    if (!named_clips.empty()) {
                        AnimationClip all_clip = asset.animations.empty()
                        ? AnimationClip{}
                        : std::move(asset.animations[0]);
                        asset.animations = std::move(named_clips);
                        if (all_clip.frame_count > 0) {
                            asset.animations.push_back(std::move(all_clip));
                        }
                    }
                }
            }
        }

        return asset;
    }

    if (fmt == ModelFormat::Mdc) {
        ModelAsset asset = MdcLoader::LoadFromVfs(vfs, norm);

        if (options.apply_default_q3_skin) {
            const auto skins = Q3SkinParser::FindSkinsForModel(vfs, norm);
            if (!skins.empty()) {
                if (const auto skin_map = Q3SkinParser::LoadFromVfs(vfs, skins[0].virtual_path)) {
                    ApplyQ3Skin(asset, *skin_map);
                }
            }
        }
        return asset;
    }

    if (fmt == ModelFormat::Mds) {
        ModelAsset asset = MdsLoader::LoadFromVfs(vfs, norm, options.apply_rtcw_anim_cfg);

        if (options.apply_default_q3_skin) {
            const auto skins = Q3SkinParser::FindSkinsForModel(vfs, norm);
            if (!skins.empty()) {
                if (const auto skin_map = Q3SkinParser::LoadFromVfs(vfs, skins[0].virtual_path)) {
                    ApplyQ3Skin(asset, *skin_map);
                }
            }
        }
        return asset;
    }

    if (fmt == ModelFormat::Iqm) {
        ModelAsset asset = IqmLoader::LoadFromVfs(vfs, norm);
        if (options.apply_default_q3_skin) {
            const auto skins = Q3SkinParser::FindSkinsForModel(vfs, norm);
            if (!skins.empty()) {
                if (const auto skin_map = Q3SkinParser::LoadFromVfs(vfs, skins[0].virtual_path)) {
                    ApplyQ3Skin(asset, *skin_map);
                }
            }
        }
        return asset;
    }

    // MD5, glTF, GLB, FBX, OBJ -> Assimp поверх read-only VFS
    ModelAsset asset = AssimpModelLoader::LoadFromVfs(vfs, norm, options);
    if (!options.md5anim_override_path.empty() && !asset.animations.empty()) {
        asset.animations[0].name = util::FileStem(options.md5anim_override_path);
    }
    if (fmt == ModelFormat::Md5) {
        ApplyQ2RemasterMd5Fixups(vfs, asset, options);
    }
    return asset;
}

void ModelLoader::ApplyQ3Skin(ModelAsset& asset, const Q3SkinMap& skin) {
    for (const auto& sub : asset.meshes) {
        if (sub.material_index >= asset.materials.size()) {
            continue;
        }
        auto tex = skin.FindTextureForSurface(sub.name);
        if (!tex) {
            tex = skin.FindTextureForSurface(asset.materials[sub.material_index].name);
        }
        if (tex) {
            asset.materials[sub.material_index].diffuse_texture_path = std::string(*tex);
        }
    }
}

std::vector<Q3SkinOption> ModelLoader::FindSkinOptions(
    const vfs::VirtualFileSystem& vfs,
    const ModelAsset& asset) {
    const std::string norm = util::NormalizeVirtualPath(asset.source_virtual_path);
    if (norm.empty()) {
        return {};
    }

    const std::string_view fname = util::FileName(norm);
    const std::string fstem = util::ToLowerAscii(util::FileStem(norm));
    const bool is_weapon_model = (fstem == "weapon" || fname.starts_with("w_") || fname.starts_with("a_"));
    const std::string dir = util::ParentDir(norm);
    const auto extra_dirs = ResolveExternalSearchDirs(vfs, norm);

    std::vector<Q3SkinOption> out;
    std::unordered_set<std::string> locked_local_stems;
    std::unordered_set<std::string> scanned_local_dirs;

    if (asset.format == ModelFormat::Md3 ||
        asset.format == ModelFormat::Mdc ||
        asset.format == ModelFormat::Mds) {
        out = Q3SkinParser::FindSkinsForModel(vfs, norm);
        for (const auto& opt : out) {
            locked_local_stems.insert(util::ToLowerAscii(opt.skin_name));
        }
    } else if (asset.format == ModelFormat::Md2 ||
               asset.format == ModelFormat::Md5 ||
               asset.format == ModelFormat::Iqm) {
        std::map<std::string, Q3SkinOption> by_stem;

        auto offer_texture = [&](const std::string& tex_vpath, bool from_builtin, bool respect_locks) {
            if (tex_vpath.empty()) {
                return;
            }
            const std::string stem = util::ToLowerAscii(util::FileStem(tex_vpath));
            if (stem.empty()) {
                return;
            }
            if (!from_builtin && IsAuxiliarySkinTextureStem(stem, is_weapon_model)) {
                return;
            }
            if (respect_locks && locked_local_stems.contains(stem)) {
                return;
            }

            const auto it = by_stem.find(stem);
            if (it == by_stem.end()) {
                by_stem.emplace(stem, Q3SkinOption{ stem, tex_vpath });
            } else if (TextureFormatPriority(tex_vpath) > TextureFormatPriority(it->second.virtual_path)) {
                it->second.virtual_path = tex_vpath;
            }
        };

        auto scan_dir_into_map = [&](const std::string& sdir, bool respect_locks) {
            static constexpr std::array<std::string_view, 6> kExts = { ".png", ".tga", ".jpg", ".jpeg", ".dds", ".pcx" };
            for (const auto ext : kExts) {
                for (const auto& entry : vfs.FindInDirectory(sdir, ext, false)) {
                    offer_texture(entry.virtual_path, false, respect_locks);
                }
            }
            scanned_local_dirs.insert(util::ToLowerAscii(sdir));
        };

        if (!dir.empty()) {
            scan_dir_into_map(dir, false);
            for (const auto& [stem, _] : by_stem) {
                locked_local_stems.insert(stem);
            }
        }

        // Для MD5 в подпапке .../md5/:
        // - у монстров/пропсов при наличии собственных текстур в md5/ старые .pcx из ../ не подмешиваем;
        // - у players/<model>/md5/ (и если md5/ пуста) добавляем скины из ../, сохраняя строгий приоритет файлов из md5/.
        if (asset.format == ModelFormat::Md5 && IsMd5Subdir(dir)) {
            const std::string parent = ParentDirectoryOfDir(dir);
            if (!parent.empty() && (by_stem.empty() || IsPlayerModelDirectory(parent))) {
                scan_dir_into_map(parent, true);
                for (const auto& [stem, _] : by_stem) {
                    locked_local_stems.insert(stem);
                }
            }
        }

        if (asset.format == ModelFormat::Md2) {
            for (const auto& mat : asset.materials) {
                if (!mat.diffuse_texture_path.empty()) {
                    offer_texture(mat.diffuse_texture_path, true, false);
                }
            }
            for (const auto& [stem, _] : by_stem) {
                locked_local_stems.insert(stem);
            }
        }

        out.reserve(by_stem.size());
        for (auto& [_, opt] : by_stem) {
            out.push_back(std::move(opt));
        }
    }

    // Дополняем список скинами из внешних каталогов (extra_skin_dirs)
    std::vector<std::pair<std::string, std::unordered_set<std::string>>> scanned_ext_stems;
    std::unordered_set<std::string> seen_ext_paths;

    for (const auto& ext_dir : extra_dirs.skin_dirs) {
        const std::string ext_dir_low = util::ToLowerAscii(ext_dir);
        if (scanned_local_dirs.contains(ext_dir_low)) {
            continue;
        }

        const std::string dir_label = StripTrailingSlash(ext_dir);

        // Для совместимости с Q3/RTCW-паками также подбираем внешние .skin-файлы
        for (const auto& entry : vfs.FindInDirectory(ext_dir, ".skin", false)) {
            if (!seen_ext_paths.insert(util::ToLowerAscii(entry.virtual_path)).second) {
                continue;
            }
            const std::string stem = util::ToLowerAscii(util::FileStem(entry.virtual_path));
            out.push_back(Q3SkinOption{ stem + " (" + dir_label + ")", entry.virtual_path });
        }

        const auto ext_tex = CollectDiffuseTexturesInDir(vfs, ext_dir, is_weapon_model);
        if (ext_tex.empty()) {
            continue;
        }

        // Сохраняем приоритет подпапки .../md5/ над её собственным родителем ../
        std::unordered_set<std::string> blocked_stems = locked_local_stems;
        for (const auto& [prev_dir, prev_stems] : scanned_ext_stems) {
            if (IsMd5Subdir(prev_dir) && ParentDirectoryOfDir(prev_dir) == ext_dir_low) {
                blocked_stems.insert(prev_stems.begin(), prev_stems.end());
            }
        }

        std::unordered_set<std::string> cur_stems;
        for (const auto& [stem, vpath] : ext_tex) {
            if (blocked_stems.contains(stem)) {
                continue;
            }
            if (!seen_ext_paths.insert(util::ToLowerAscii(vpath)).second) {
                continue;
            }
            cur_stems.insert(stem);
            out.push_back(Q3SkinOption{ stem + " (" + dir_label + ")", vpath });
        }

        scanned_ext_stems.emplace_back(ext_dir_low, std::move(cur_stems));
    }

    return out;
}

bool ModelLoader::ApplySkinOption(
    const vfs::VirtualFileSystem& vfs,
    ModelAsset& asset,
    std::string_view skin_virtual_path) {
    const std::string norm = util::NormalizeVirtualPath(skin_virtual_path);
    if (norm.empty()) {
        return false;
    }

    if (norm.ends_with(".skin")) {
        const auto skin_map = Q3SkinParser::LoadFromVfs(vfs, norm);
        if (!skin_map) {
            return false;
        }
        ApplyQ3Skin(asset, *skin_map);
        return true;
    }

    if (asset.materials.empty()) {
        return false;
    }

    if (asset.format == ModelFormat::Md2) {
        asset.materials[0].diffuse_texture_path = norm;
        return true;
    }

    bool applied = false;
    for (auto& mat : asset.materials) {
        const std::string lower_name = util::ToLowerAscii(mat.name);
        const std::string lower_tex = util::ToLowerAscii(mat.diffuse_texture_path);
        if (textures::Q4MaterialTable::IsKnownInvisibleName(lower_name) ||
            textures::Q4MaterialTable::IsKnownInvisibleName(lower_tex)) {
            continue;
        }
        mat.diffuse_texture_path = norm;
        applied = true;
    }
    return applied;
}

std::vector<std::string> ModelLoader::FindExternalMd5Animations(
    const vfs::VirtualFileSystem& vfs,
    std::string_view md5mesh_virtual_path) {
    const std::string norm = util::NormalizeVirtualPath(md5mesh_virtual_path);
    const std::string dir = util::ParentDir(norm);

    std::vector<std::string> result;
    if (dir.empty()) {
        return result;
    }

    for (const auto& entry : vfs.FindInDirectory(dir, ".md5anim", true)) {
        result.push_back(entry.virtual_path);
    }
    return result;
}

std::optional<AnimationClip> ModelLoader::LoadExternalMd5Animation(
    const vfs::VirtualFileSystem& vfs,
    std::string_view md5mesh_virtual_path,
    std::string_view md5anim_virtual_path,
    std::string_view base_prefix) {
    ModelLoadOptions opts;
    opts.calc_tangents = false;
    opts.base_prefix = std::string(base_prefix);
    opts.md5anim_override_path = util::NormalizeVirtualPath(md5anim_virtual_path);

    ModelAsset loaded = AssimpModelLoader::LoadFromVfs(vfs, md5mesh_virtual_path, opts);
    if (loaded.animations.empty()) {
        return std::nullopt;
    }

    AnimationClip clip = std::move(loaded.animations[0]);
    clip.name = util::FileStem(opts.md5anim_override_path);
    return clip;
}

std::vector<vfs::FileEntry> ModelLoader::ListSupportedModels(const vfs::VirtualFileSystem& vfs) {
    static constexpr std::array<std::string_view, 10> kExts = {
        ".md2", ".md3", ".mdc", ".mds", ".md5mesh", ".iqm", ".gltf", ".glb", ".fbx", ".obj"
    };

    std::vector<vfs::FileEntry> out;
    std::unordered_set<std::string> seen;

    for (const auto ext : kExts) {
        auto entries = vfs.FindByExtension(ext);
        for (auto& e : entries) {
            if (seen.insert(e.virtual_path).second) {
                out.push_back(std::move(e));
            }
        }
    }

    std::sort(out.begin(), out.end(), [](const vfs::FileEntry& a, const vfs::FileEntry& b) {
        return a.virtual_path < b.virtual_path;
    });
    return out;
}

} // namespace dequake::models
