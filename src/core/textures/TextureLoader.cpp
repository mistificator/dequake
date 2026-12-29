#include "textures/TextureLoader.hpp"
#include "textures/DdsLoader.hpp"
#include "textures/LiveTextureOverlay.hpp"
#include "textures/PcxLoader.hpp"
#include "textures/WalLoader.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_set>
#include <vector>

#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_TGA
#define STBI_ONLY_JPEG
#include <stb_image.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

namespace dequake::textures {

namespace {

struct SplitExt {
    std::string stem;
    std::string ext; // Включает точку, например ".pcx", или пусто
};

SplitExt SplitKnownImageExtension(std::string_view path) {
    static constexpr std::array<std::string_view, 7> kKnownExts = {
        ".png", ".tga", ".dds", ".jpg", ".jpeg", ".pcx", ".wal"
    };
    for (const auto ext : kKnownExts) {
        if (path.size() > ext.size() && path.ends_with(ext)) {
            return SplitExt{
                std::string(path.substr(0, path.size() - ext.size())),
                std::string(ext)
            };
        }
    }
    return SplitExt{ std::string(path), {} };
}

std::string EnsureTrailingSlash(std::string p) {
    p = vfs::VirtualFileSystem::NormalizePath(p);
    if (!p.empty()) {
        p.push_back('/');
    }
    return p;
}

std::string FileNameOnly(std::string_view path) {
    const std::size_t slash = path.rfind('/');
    return std::string((slash == std::string_view::npos) ? path : path.substr(slash + 1));
}

std::string ParentDir(std::string_view path) {
    const std::size_t slash = path.rfind('/');
    if (slash == std::string_view::npos) {
        return {};
    }
    return std::string(path.substr(0, slash + 1));
}

std::string LeafDirName(std::string_view dir_with_slash) {
    std::string_view s = dir_with_slash;
    while (!s.empty() && s.back() == '/') {
        s.remove_suffix(1);
    }
    const std::size_t slash = s.rfind('/');
    return std::string((slash == std::string_view::npos) ? s : s.substr(slash + 1));
}

// Извлекает корень подмода/аддона из пути модели (напр. "q2_remaster/rogue/models/..." -> "q2_remaster/rogue/")
std::string ExtractAssetModRoot(std::string_view asset_dir) {
    if (const std::size_t pos = asset_dir.find("/models/"); pos != std::string_view::npos) {
        return std::string(asset_dir.substr(0, pos + 1));
    }
    if (const std::size_t pos = asset_dir.find("/players/"); pos != std::string_view::npos) {
        return std::string(asset_dir.substr(0, pos + 1));
    }
    return {};
}

bool HasQ4MapSuffix(std::string_view stem) noexcept {
    return stem.ends_with("_d") ||
           stem.ends_with("_c") ||
           stem.ends_with("_s") ||
           stem.ends_with("_g") ||
           stem.ends_with("_h") ||
           stem.ends_with("_local") ||
           stem.ends_with("_bmp") ||
           stem.ends_with("_add");
}

bool IsAuxiliaryNonDiffuseStem(std::string_view stem) noexcept {
    return stem.ends_with("_i") ||
           stem.ends_with("_n") ||
           stem.ends_with("_normal") ||
           stem.ends_with("_local") ||
           stem.ends_with("_bump") ||
           stem.ends_with("_bmp") ||
           stem.ends_with("_s") ||
           stem.ends_with("_spec") ||
           stem.ends_with("_g") ||
           stem.ends_with("_glow") ||
           stem.ends_with("_h") ||
           stem.ends_with("_height") ||
           stem.ends_with("_rough") ||
           stem.ends_with("_metal") ||
           stem.ends_with("_ao") ||
           stem.ends_with("_add") ||
           stem.ends_with("_mask");
}

struct AssetSearchPlan {
    std::vector<std::string> stems;
    std::vector<std::string> dds_mirror_stems;
    std::string preferred_orig_ext;
};

} // namespace

std::string TextureLoader::ExtractMapPrefix(std::string_view map_virtual_path) {
    const std::string norm = vfs::VirtualFileSystem::NormalizePath(map_virtual_path);
    const std::size_t pos = norm.find("/maps/");
    if (pos != std::string::npos) {
        return norm.substr(0, pos + 1);
    }
    return {};
}

std::string TextureLoader::CollapseDotSegments(std::string_view normalized_path) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;

    while (start <= normalized_path.size()) {
        const std::size_t slash = normalized_path.find('/', start);
        const std::size_t len = (slash == std::string_view::npos)
                                    ? (normalized_path.size() - start)
                                    : (slash - start);
        const std::string_view seg = normalized_path.substr(start, len);

        if (seg == "..") {
            if (!parts.empty()) {
                parts.pop_back();
            }
        } else if (!seg.empty() && seg != ".") {
            parts.push_back(seg);
        }

        if (slash == std::string_view::npos) {
            break;
        }
        start = slash + 1;
    }

    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) {
            out.push_back('/');
        }
        out.append(parts[i]);
    }
    return out;
}

TextureLoader::TextureLoader(const vfs::VirtualFileSystem& vfs, std::string source_virtual_prefix)
    : vfs_(vfs)
    , prefix_(EnsureTrailingSlash(std::move(source_virtual_prefix)))
    , q3_shaders_(vfs, prefix_)
    , q4_materials_(vfs, prefix_) {
    if (auto bytes = ReadWithPrefixFallback("pics/colormap.pcx")) {
        if (auto pal = Palette::LoadFromPcx(*bytes)) {
            palette_ = *pal;
            return;
        }
    }
    for (const auto& entry : vfs_.FindByExtension(".pcx")) {
        if (entry.virtual_path.ends_with("pics/colormap.pcx")) {
            if (auto bytes = vfs_.ReadBytes(entry.virtual_path)) {
                if (auto pal = Palette::LoadFromPcx(*bytes)) {
                    palette_ = *pal;
                    return;
                }
            }
        }
    }
}

bool TextureLoader::IsNonVisualMaterial(std::string_view raw_texture_path) const {
    if (raw_texture_path.empty()) {
        return false;
    }
    return q4_materials_.Lookup(raw_texture_path).kind == Q4MaterialKind::Invisible;
}

std::optional<std::vector<std::byte>> TextureLoader::ReadWithPrefixFallback(std::string_view relative_path) const {
    if (!prefix_.empty()) {
        if (auto bytes = vfs_.ReadBytes(prefix_ + std::string(relative_path))) {
            return bytes;
        }
    }
    return vfs_.ReadBytes(relative_path);
}

glm::vec2 TextureLoader::ResolveBaseSize(std::string_view texture_name) const {
    const std::string norm_name = vfs::VirtualFileSystem::NormalizePath(texture_name);
    if (const auto it = size_cache_.find(norm_name); it != size_cache_.end()) {
        return it->second;
    }

    glm::vec2 result(64.0f, 64.0f);
    const std::string base = "textures/" + norm_name;

    if (auto wal = ReadWithPrefixFallback(base + ".wal")) {
        if (const auto dims = WalLoader::ReadDimensions(*wal)) {
            result = *dims;
        }
    } else {
        static constexpr std::array<std::string_view, 4> kExts = { ".png", ".tga", ".jpg", ".jpeg" };
        for (const auto ext : kExts) {
            if (auto data = ReadWithPrefixFallback(base + std::string(ext))) {
                int w = 0, h = 0, comp = 0;
                if (stbi_info_from_memory(reinterpret_cast<const stbi_uc*>(data->data()),
                                          static_cast<int>(data->size()), &w, &h, &comp) &&
                    w > 0 && h > 0) {
                    result = glm::vec2(static_cast<float>(w), static_cast<float>(h));
                    break;
                }
            }
        }
    }

    size_cache_[norm_name] = result;
    return result;
}

std::optional<RgbaImage> TextureLoader::DecodeWithStb(std::span<const std::byte> bytes) const {
    if (bytes.empty()) {
        return std::nullopt;
    }
    stbi_set_flip_vertically_on_load(0);

    int w = 0, h = 0, comp = 0;
    stbi_uc* decoded = stbi_load_from_memory(
        reinterpret_cast<const stbi_uc*>(bytes.data()),
        static_cast<int>(bytes.size()), &w, &h, &comp, 4);
    if (!decoded || w <= 0 || h <= 0) {
        if (decoded) {
            stbi_image_free(decoded);
        }
        return std::nullopt;
    }

    RgbaImage img;
    img.width = static_cast<std::uint32_t>(w);
    img.height = static_cast<std::uint32_t>(h);
    const std::size_t byte_size = static_cast<std::size_t>(w) * h * 4U;
    img.pixels.resize(byte_size);
    std::memcpy(img.pixels.data(), decoded, byte_size);
    stbi_image_free(decoded);
    return img;
}

std::optional<RgbaImage> TextureLoader::DecodeByExtension(
    std::span<const std::byte> bytes,
    std::string_view extension) const {
    if (extension == ".dds") {
        return DdsLoader::Decode(bytes);
    }
    if (extension == ".pcx") {
        return PcxLoader::Decode(bytes, palette_);
    }
    if (extension == ".wal") {
        return WalLoader::Decode(bytes, palette_);
    }
    if (extension == ".png" || extension == ".tga" || extension == ".jpg" || extension == ".jpeg") {
        return DecodeWithStb(bytes);
    }
    return std::nullopt;
}

std::optional<RgbaImage> TextureLoader::LoadExactVfsTexture(
    std::string_view virtual_path,
    bool include_live) const {
    const std::string norm = vfs::VirtualFileSystem::NormalizePath(virtual_path);
    if (norm.empty()) {
        return std::nullopt;
    }

    if (include_live) {
        if (auto live = LiveTextureOverlay::Global().Find(norm); live && live->Valid()) {
            return *live;
        }
    }

    const auto [stem, ext] = SplitKnownImageExtension(norm);
    (void)stem;
    if (ext.empty()) {
        return std::nullopt;
    }
    if (auto bytes = vfs_.ReadBytes(norm)) {
        if (auto img = DecodeByExtension(*bytes, ext); img && img->Valid()) {
            return img;
        }
    }
    return std::nullopt;
}

std::string TextureLoader::ResolveWorldTexturePath(std::string_view texture_name, bool prefer_hd) const {
    const std::string norm_name = vfs::VirtualFileSystem::NormalizePath(texture_name);
    if (norm_name.empty()) {
        return {};
    }
    const std::string base = "textures/" + norm_name;

    if (prefer_hd) {
        static constexpr std::array<std::string_view, 5> kHdExts = { ".png", ".tga", ".dds", ".jpg", ".jpeg" };
        for (const auto ext : kHdExts) {
            const std::string rel = base + std::string(ext);
            if (vfs_.Exists(rel)) {
                return rel;
            }
            if (!prefix_.empty() && vfs_.Exists(prefix_ + rel)) {
                return prefix_ + rel;
            }
        }
    }

    if (!prefix_.empty() && vfs_.Exists(prefix_ + base + ".wal")) {
        return prefix_ + base + ".wal";
    }
    if (vfs_.Exists(base + ".wal")) {
        return base + ".wal";
    }
    return {};
}

std::optional<RgbaImage> TextureLoader::LoadTexture(
    std::string_view texture_name,
    bool prefer_hd,
    bool include_live,
    std::string* out_resolved_vpath) const {
    const std::string norm_name = vfs::VirtualFileSystem::NormalizePath(texture_name);
    const std::string base = "textures/" + norm_name;

    if (include_live) {
        const auto& overlay = LiveTextureOverlay::Global();
        if (!overlay.Empty()) {
            if (!prefix_.empty()) {
                if (auto live = overlay.Find(prefix_ + base); live && live->Valid()) {
                    if (out_resolved_vpath) *out_resolved_vpath = prefix_ + base;
                    return *live;
                }
            }
            if (auto live = overlay.Find(base); live && live->Valid()) {
                if (out_resolved_vpath) *out_resolved_vpath = base;
                return *live;
            }
            if (auto live = overlay.Find(norm_name); live && live->Valid()) {
                if (out_resolved_vpath) *out_resolved_vpath = base;
                return *live;
            }
        }
    }

    if (prefer_hd) {
        static constexpr std::array<std::string_view, 5> kHdExts = { ".png", ".tga", ".dds", ".jpg", ".jpeg" };
        for (const auto ext : kHdExts) {
            const std::string rel = base + std::string(ext);
            if (auto global_bytes = vfs_.ReadBytes(rel)) {
                if (auto img = DecodeByExtension(*global_bytes, ext)) {
                    if (out_resolved_vpath) *out_resolved_vpath = rel;
                    return img;
                }
            }
            if (!prefix_.empty()) {
                const std::string local = prefix_ + rel;
                if (auto local_bytes = vfs_.ReadBytes(local)) {
                    if (auto img = DecodeByExtension(*local_bytes, ext)) {
                        if (out_resolved_vpath) *out_resolved_vpath = local;
                        return img;
                    }
                }
            }
        }
    }

    if (!prefix_.empty()) {
        const std::string local_wal = prefix_ + base + ".wal";
        if (auto wal = vfs_.ReadBytes(local_wal)) {
            if (auto img = WalLoader::Decode(*wal, palette_)) {
                if (out_resolved_vpath) *out_resolved_vpath = local_wal;
                return img;
            }
        }
    }
    const std::string root_wal = base + ".wal";
    if (auto wal = vfs_.ReadBytes(root_wal)) {
        if (auto img = WalLoader::Decode(*wal, palette_)) {
            if (out_resolved_vpath) *out_resolved_vpath = root_wal;
            return img;
        }
    }

    return std::nullopt;
}

std::string TextureLoader::FindFallbackSkinPathInDir(std::string_view dir, bool prefer_hd) const {
    const std::string dir_norm = EnsureTrailingSlash(std::string(dir));
    if (dir_norm.empty()) {
        return {};
    }

    struct Candidate {
        std::string path;
        int score = 0;
    };

    std::vector<Candidate> candidates;
    for (const auto& entry : vfs_.FindInDirectory(dir_norm, "", false)) {
        const auto [full_stem, ext] = SplitKnownImageExtension(entry.virtual_path);
        if (ext.empty()) {
            continue;
        }
        const std::string fname = FileNameOnly(full_stem);
        if (fname.empty() || IsAuxiliaryNonDiffuseStem(fname)) {
            continue;
        }

        const bool is_hd = (ext == ".png" || ext == ".tga" || ext == ".dds" || ext == ".jpg" || ext == ".jpeg");
        int score = 0;
        if (prefer_hd ? is_hd : !is_hd) {
            score += 100;
        }
        if (fname == "skin") {
            score += 50;
        } else if (fname.starts_with("skin")) {
            score += 35;
        } else if (fname == "tris") {
            score += 20;
        }

        candidates.push_back(Candidate{ entry.virtual_path, score });
    }

    if (candidates.empty()) {
        return {};
    }

    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.score != b.score) {
            return a.score > b.score;
        }
        return a.path < b.path;
    });
    return candidates.front().path;
}

std::optional<RgbaImage> TextureLoader::TryFindFallbackSkinInDir(
    std::string_view dir,
    bool prefer_hd,
    bool include_live,
    std::string* out_resolved_vpath) const {
    const std::string dir_norm = EnsureTrailingSlash(std::string(dir));
    if (dir_norm.empty()) {
        return std::nullopt;
    }

    struct Candidate {
        std::string path;
        std::string ext;
        int score = 0;
    };

    std::vector<Candidate> candidates;
    for (const auto& entry : vfs_.FindInDirectory(dir_norm, "", false)) {
        const auto [full_stem, ext] = SplitKnownImageExtension(entry.virtual_path);
        if (ext.empty()) {
            continue;
        }
        const std::string fname = FileNameOnly(full_stem);
        if (fname.empty() || IsAuxiliaryNonDiffuseStem(fname)) {
            continue;
        }

        const bool is_hd = (ext == ".png" || ext == ".tga" || ext == ".dds" || ext == ".jpg" || ext == ".jpeg");
        int score = 0;
        if (prefer_hd ? is_hd : !is_hd) {
            score += 100;
        }
        if (fname == "skin") {
            score += 50;
        } else if (fname.starts_with("skin")) {
            score += 35;
        } else if (fname == "tris") {
            score += 20;
        }

        candidates.push_back(Candidate{ entry.virtual_path, ext, score });
    }

    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.score != b.score) {
            return a.score > b.score;
        }
        return a.path < b.path;
    });

    for (const auto& c : candidates) {
        if (include_live) {
            if (auto live = LiveTextureOverlay::Global().Find(c.path); live && live->Valid()) {
                if (out_resolved_vpath) *out_resolved_vpath = c.path;
                return *live;
            }
        }
        if (auto bytes = vfs_.ReadBytes(c.path)) {
            if (auto img = DecodeByExtension(*bytes, c.ext); img && img->Valid()) {
                if (out_resolved_vpath) *out_resolved_vpath = c.path;
                return img;
            }
        }
    }
    return std::nullopt;
}

std::string TextureLoader::ResolveAssetTexturePath(
    std::string_view raw_texture_path,
    std::string_view asset_dir,
    bool prefer_hd) const {
    const std::string raw_norm = vfs::VirtualFileSystem::NormalizePath(raw_texture_path);
    if (raw_norm.empty()) {
        return {};
    }

    const std::string dir_norm = EnsureTrailingSlash(std::string(asset_dir));
    const std::string mod_root = ExtractAssetModRoot(dir_norm);

    std::vector<std::string> candidate_paths;
    const auto q4_lookup = q4_materials_.Lookup(raw_norm);
    if (q4_lookup.kind == Q4MaterialKind::Invisible) {
        return {};
    }
    if (q4_lookup.kind == Q4MaterialKind::Visual && !q4_lookup.diffuse_path.empty()) {
        candidate_paths.push_back(q4_lookup.diffuse_path);
    }
    if (auto q3_map = q3_shaders_.ResolveMap(raw_norm)) {
        candidate_paths.push_back(std::move(*q3_map));
    }
    candidate_paths.push_back(raw_norm);

    std::vector<std::string> stems;
    std::vector<std::string> dds_mirror_stems;
    std::unordered_set<std::string> seen_stems;
    std::unordered_set<std::string> seen_dds;
    std::string preferred_orig_ext;

    auto push_stem = [&](std::string candidate) {
        candidate = CollapseDotSegments(candidate);
        if (!candidate.empty() && seen_stems.insert(candidate).second) {
            stems.push_back(std::move(candidate));
        }
    };

    auto push_dds_mirror = [&](std::string local_stem) {
        local_stem = CollapseDotSegments(local_stem);
        if (local_stem.empty()) return;
        if (!prefix_.empty() && local_stem.starts_with(prefix_)) {
            local_stem = local_stem.substr(prefix_.size());
        }
        if (local_stem.starts_with("dds/")) {
            local_stem = local_stem.substr(4U);
        }
        if (local_stem.empty()) return;
        if (!prefix_.empty()) {
            std::string p = prefix_ + "dds/" + local_stem;
            if (seen_dds.insert(p).second) dds_mirror_stems.push_back(std::move(p));
        }
        std::string root_p = "dds/" + local_stem;
        if (seen_dds.insert(root_p).second) dds_mirror_stems.push_back(std::move(root_p));
    };

    const bool in_md5_dir = (dir_norm == "md5/" || dir_norm.ends_with("/md5/"));

    auto expand_one_stem = [&](const std::string& raw_stem) {
        const std::string collapsed = CollapseDotSegments(raw_stem);
        if (collapsed.empty()) return;
        const std::string fname = FileNameOnly(collapsed);

        if (in_md5_dir) {
            if (collapsed.starts_with(dir_norm)) push_stem(collapsed);
            push_stem(dir_norm + fname);
            push_stem(dir_norm + raw_stem);
            push_stem(collapsed);
            if (!mod_root.empty() && !collapsed.starts_with(mod_root)) push_stem(mod_root + collapsed);
            if (!prefix_.empty() && !collapsed.starts_with(prefix_)) push_stem(prefix_ + collapsed);
        } else if (prefer_hd) {
            push_stem(collapsed);
            if (!dir_norm.empty()) {
                push_stem(dir_norm + fname);
                push_stem(dir_norm + raw_stem);
            }
            if (!mod_root.empty() && !collapsed.starts_with(mod_root)) push_stem(mod_root + collapsed);
            if (!prefix_.empty() && !collapsed.starts_with(prefix_)) push_stem(prefix_ + collapsed);
        } else {
            if (!dir_norm.empty()) {
                push_stem(dir_norm + fname);
                push_stem(dir_norm + raw_stem);
            }
            if (!mod_root.empty() && !collapsed.starts_with(mod_root)) push_stem(mod_root + collapsed);
            if (!prefix_.empty() && !collapsed.starts_with(prefix_)) push_stem(prefix_ + collapsed);
            push_stem(collapsed);
        }

        push_dds_mirror(collapsed);

        if (!collapsed.starts_with("textures/")) {
            if (!mod_root.empty() && !collapsed.starts_with(mod_root)) push_stem(mod_root + "textures/" + collapsed);
            if (!prefix_.empty() && !collapsed.starts_with(prefix_)) push_stem(prefix_ + "textures/" + collapsed);
            push_stem("textures/" + collapsed);
            push_dds_mirror("textures/" + collapsed);
        }
    };

    for (const auto& cand : candidate_paths) {
        const auto [stem, ext] = SplitKnownImageExtension(cand);
        if (preferred_orig_ext.empty() && !ext.empty()) {
            preferred_orig_ext = ext;
        }
        expand_one_stem(stem);
        if (!HasQ4MapSuffix(stem)) {
            expand_one_stem(stem + "_d");
            expand_one_stem(stem + "_c");
        } else if (stem.size() > 2U && stem.ends_with("_d")) {
            expand_one_stem(stem.substr(0, stem.size() - 2U));
        }
        if (const std::size_t gpos = stem.find("models/weapons/g_"); gpos != std::string::npos) {
            std::string v_stem = stem;
            v_stem[gpos + 15U] = 'v';
            expand_one_stem(v_stem);
            const std::string v_skin = ParentDir(v_stem) + "skin";
            if (v_skin != v_stem) expand_one_stem(v_skin);
        }
    }

    auto find_first_existing = [&](const std::vector<std::string>& list,
                                   std::span<const std::string_view> extensions) -> std::string {
        for (const auto& s : list) {
            for (const auto ext : extensions) {
                const std::string cand = s + std::string(ext);
                if (vfs_.Exists(cand)) return cand;
            }
        }
        return {};
    };

    static constexpr std::array<std::string_view, 1> kDdsOnly = { ".dds" };

    if (prefer_hd) {
        static constexpr std::array<std::string_view, 5> kHdExts = { ".png", ".tga", ".dds", ".jpg", ".jpeg" };
        if (auto p = find_first_existing(stems, kHdExts); !p.empty()) return p;
        if (auto p = find_first_existing(dds_mirror_stems, kDdsOnly); !p.empty()) return p;
        static constexpr std::array<std::string_view, 2> kRetroExts = { ".pcx", ".wal" };
        if (auto p = find_first_existing(stems, kRetroExts); !p.empty()) return p;
    } else {
        std::vector<std::string_view> ordered_exts;
        auto push_ext = [&](std::string_view ext) {
            if (!ext.empty() && std::find(ordered_exts.begin(), ordered_exts.end(), ext) == ordered_exts.end()) {
                ordered_exts.push_back(ext);
            }
        };
        push_ext(preferred_orig_ext);
        push_ext(".pcx");
        push_ext(".wal");
        push_ext(".tga");
        push_ext(".dds");
        push_ext(".jpg");
        push_ext(".jpeg");
        push_ext(".png");

        if (auto p = find_first_existing(stems, ordered_exts); !p.empty()) return p;
        if (auto p = find_first_existing(dds_mirror_stems, kDdsOnly); !p.empty()) return p;
    }

    const bool same_leaf_dir = !dir_norm.empty() &&
                               LeafDirName(dir_norm) == LeafDirName(ParentDir(raw_norm));
    if (!dir_norm.empty() && (preferred_orig_ext == ".pcx" || same_leaf_dir)) {
        if (auto p = FindFallbackSkinPathInDir(dir_norm, prefer_hd); !p.empty()) return p;
        if (const std::size_t gpos = dir_norm.find("models/weapons/g_"); gpos != std::string::npos) {
            std::string v_dir = dir_norm;
            v_dir[gpos + 15U] = 'v';
            if (auto p = FindFallbackSkinPathInDir(v_dir, prefer_hd); !p.empty()) return p;
        }
    }

    return {};
}

std::optional<RgbaImage> TextureLoader::LoadAssetTexture(
    std::string_view raw_texture_path,
    std::string_view asset_dir,
    bool prefer_hd,
    bool include_live,
    std::string* out_resolved_vpath) const {
    const std::string raw_norm = vfs::VirtualFileSystem::NormalizePath(raw_texture_path);
    if (raw_norm.empty()) {
        return std::nullopt;
    }

    const std::string dir_norm = EnsureTrailingSlash(std::string(asset_dir));
    const std::string mod_root = ExtractAssetModRoot(dir_norm);

    // 1. Резолв через таблицы материалов Quake 4 (.mtr) и шейдеров Quake III (.shader)
    std::vector<std::string> candidate_paths;
    const auto q4_lookup = q4_materials_.Lookup(raw_norm);
    if (q4_lookup.kind == Q4MaterialKind::Invisible) {
        return std::nullopt;
    }
    if (q4_lookup.kind == Q4MaterialKind::Visual && !q4_lookup.diffuse_path.empty()) {
        candidate_paths.push_back(q4_lookup.diffuse_path);
    }
    if (auto q3_map = q3_shaders_.ResolveMap(raw_norm)) {
        candidate_paths.push_back(std::move(*q3_map));
    }
    candidate_paths.push_back(raw_norm);

    // 2. Собираем упорядоченные основы путей (стандартные + корень подмода + папка модели + зеркало dds/)
    std::vector<std::string> stems;
    std::vector<std::string> dds_mirror_stems;
    std::unordered_set<std::string> seen_stems;
    std::unordered_set<std::string> seen_dds;
    std::string preferred_orig_ext;

    auto push_stem = [&](std::string candidate) {
        candidate = CollapseDotSegments(candidate);
        if (!candidate.empty() && seen_stems.insert(candidate).second) {
            stems.push_back(std::move(candidate));
        }
    };

    auto push_dds_mirror = [&](std::string local_stem) {
        local_stem = CollapseDotSegments(local_stem);
        if (local_stem.empty()) {
            return;
        }
        if (!prefix_.empty() && local_stem.starts_with(prefix_)) {
            local_stem = local_stem.substr(prefix_.size());
        }
        if (local_stem.starts_with("dds/")) {
            local_stem = local_stem.substr(4U);
        }
        if (local_stem.empty()) {
            return;
        }
        if (!prefix_.empty()) {
            std::string p = prefix_ + "dds/" + local_stem;
            if (seen_dds.insert(p).second) {
                dds_mirror_stems.push_back(std::move(p));
            }
        }
        std::string root_p = "dds/" + local_stem;
        if (seen_dds.insert(root_p).second) {
            dds_mirror_stems.push_back(std::move(root_p));
        }
    };

    const bool in_md5_dir = (dir_norm == "md5/" || dir_norm.ends_with("/md5/"));

    auto expand_one_stem = [&](const std::string& raw_stem) {
        const std::string collapsed = CollapseDotSegments(raw_stem);
        if (collapsed.empty()) {
            return;
        }

        const std::string fname = FileNameOnly(collapsed);

        if (in_md5_dir) {
            if (collapsed.starts_with(dir_norm)) {
                push_stem(collapsed);
            }
            push_stem(dir_norm + fname);
            push_stem(dir_norm + raw_stem);
            push_stem(collapsed);
            if (!mod_root.empty() && !collapsed.starts_with(mod_root)) {
                push_stem(mod_root + collapsed);
            }
            if (!prefix_.empty() && !collapsed.starts_with(prefix_)) {
                push_stem(prefix_ + collapsed);
            }
        } else if (prefer_hd) {
            push_stem(collapsed);
            if (!dir_norm.empty()) {
                push_stem(dir_norm + fname);
                push_stem(dir_norm + raw_stem);
            }
            if (!mod_root.empty() && !collapsed.starts_with(mod_root)) {
                push_stem(mod_root + collapsed);
            }
            if (!prefix_.empty() && !collapsed.starts_with(prefix_)) {
                push_stem(prefix_ + collapsed);
            }
        } else {
            if (!dir_norm.empty()) {
                push_stem(dir_norm + fname);
                push_stem(dir_norm + raw_stem);
            }
            if (!mod_root.empty() && !collapsed.starts_with(mod_root)) {
                push_stem(mod_root + collapsed);
            }
            if (!prefix_.empty() && !collapsed.starts_with(prefix_)) {
                push_stem(prefix_ + collapsed);
            }
            push_stem(collapsed);
        }

        push_dds_mirror(collapsed);

        if (!collapsed.starts_with("textures/")) {
            if (!mod_root.empty() && !collapsed.starts_with(mod_root)) {
                push_stem(mod_root + "textures/" + collapsed);
            }
            if (!prefix_.empty() && !collapsed.starts_with(prefix_)) {
                push_stem(prefix_ + "textures/" + collapsed);
            }
            push_stem("textures/" + collapsed);
            push_dds_mirror("textures/" + collapsed);
        }
    };

    for (const auto& cand : candidate_paths) {
        const auto [stem, ext] = SplitKnownImageExtension(cand);
        if (preferred_orig_ext.empty() && !ext.empty()) {
            preferred_orig_ext = ext;
        }

        expand_one_stem(stem);
        if (!HasQ4MapSuffix(stem)) {
            expand_one_stem(stem + "_d");
            expand_one_stem(stem + "_c");
        } else if (stem.size() > 2U && stem.ends_with("_d")) {
            expand_one_stem(stem.substr(0, stem.size() - 2U));
        }

        if (const std::size_t gpos = stem.find("models/weapons/g_"); gpos != std::string::npos) {
            std::string v_stem = stem;
            v_stem[gpos + 15U] = 'v';
            expand_one_stem(v_stem);
            const std::string v_skin = ParentDir(v_stem) + "skin";
            if (v_skin != v_stem) {
                expand_one_stem(v_skin);
            }
        }
    }

    // 2.5. Проверка LiveTextureOverlay (живые несохранённые правки из Texture Studio имеют высший приоритет)
    if (include_live) {
        const auto& overlay = LiveTextureOverlay::Global();
        if (!overlay.Empty()) {
            if (auto live = overlay.Find(raw_norm); live && live->Valid()) {
                if (out_resolved_vpath) *out_resolved_vpath = raw_norm;
                return *live;
            }
            for (const auto& s : stems) {
                if (auto live = overlay.Find(s); live && live->Valid()) {
                    if (out_resolved_vpath) *out_resolved_vpath = s;
                    return *live;
                }
            }
            for (const auto& s : dds_mirror_stems) {
                if (auto live = overlay.Find(s); live && live->Valid()) {
                    if (out_resolved_vpath) *out_resolved_vpath = s;
                    return *live;
                }
            }
        }
    }

    auto try_open_list = [&](const std::vector<std::string>& list,
                             std::span<const std::string_view> extensions) -> std::optional<RgbaImage> {
        for (const auto& s : list) {
            for (const auto ext : extensions) {
                const std::string cand = s + std::string(ext);
                if (auto bytes = vfs_.ReadBytes(cand)) {
                    if (auto img = DecodeByExtension(*bytes, ext); img && img->Valid()) {
                        if (out_resolved_vpath) *out_resolved_vpath = cand;
                        return img;
                    }
                }
            }
        }
        return std::nullopt;
    };

    static constexpr std::array<std::string_view, 1> kDdsOnly = { ".dds" };

    if (prefer_hd) {
        static constexpr std::array<std::string_view, 5> kHdExts = { ".png", ".tga", ".dds", ".jpg", ".jpeg" };
        if (auto img = try_open_list(stems, kHdExts)) {
            return img;
        }
        if (auto img = try_open_list(dds_mirror_stems, kDdsOnly)) {
            return img;
        }
        static constexpr std::array<std::string_view, 2> kRetroExts = { ".pcx", ".wal" };
        if (auto img = try_open_list(stems, kRetroExts)) {
            return img;
        }
    } else {
        std::vector<std::string_view> ordered_exts;
        auto push_ext = [&](std::string_view ext) {
            if (!ext.empty() && std::find(ordered_exts.begin(), ordered_exts.end(), ext) == ordered_exts.end()) {
                ordered_exts.push_back(ext);
            }
        };
        push_ext(preferred_orig_ext);
        push_ext(".pcx");
        push_ext(".wal");
        push_ext(".tga");
        push_ext(".dds");
        push_ext(".jpg");
        push_ext(".jpeg");
        push_ext(".png");

        if (auto img = try_open_list(stems, ordered_exts)) {
            return img;
        }
        if (auto img = try_open_list(dds_mirror_stems, kDdsOnly)) {
            return img;
        }
    }

    // 3. Фоллбэк для MD2 с устаревшим именем скина в заголовке (напр. proxskin.pcx / ripper.pcx)
    const bool same_leaf_dir = !dir_norm.empty() &&
                               LeafDirName(dir_norm) == LeafDirName(ParentDir(raw_norm));
    if (!dir_norm.empty() && (preferred_orig_ext == ".pcx" || same_leaf_dir)) {
        if (auto img = TryFindFallbackSkinInDir(dir_norm, prefer_hd, include_live, out_resolved_vpath)) {
            return img;
        }
        if (const std::size_t gpos = dir_norm.find("models/weapons/g_"); gpos != std::string::npos) {
            std::string v_dir = dir_norm;
            v_dir[gpos + 15U] = 'v';
            if (auto img = TryFindFallbackSkinInDir(v_dir, prefer_hd, include_live, out_resolved_vpath)) {
                return img;
            }
        }
    }

    return std::nullopt;
}

} // namespace dequake::textures
