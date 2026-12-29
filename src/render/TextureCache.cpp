#include "TextureCache.hpp"
#include "textures/LiveTextureOverlay.hpp"

#include <array>
#include <vector>

namespace dequake::render {

namespace {

std::string StripPrefixAndTextures(std::string_view canon) {
    static constexpr std::array<std::string_view, 4> kMarkers = {
        "/textures/", "/players/", "/models/", "/pics/"
    };
    for (const auto marker : kMarkers) {
        const std::size_t pos = canon.find(marker);
        if (pos != std::string_view::npos) {
            canon = canon.substr(pos + 1U);
            break;
        }
    }
    if (canon.starts_with("textures/")) {
        canon = canon.substr(9U);
    }
    return std::string(canon);
}

std::string FileNameOnly(std::string_view path) {
    const std::size_t slash = path.rfind('/');
    return std::string((slash == std::string_view::npos) ? path : path.substr(slash + 1U));
}

bool CanonicalPairMatches(std::string_view a_canon, std::string_view b_canon) {
    if (a_canon.empty() || b_canon.empty()) {
        return false;
    }
    if (a_canon == b_canon) {
        return true;
    }
    const std::string a_rel = StripPrefixAndTextures(a_canon);
    const std::string b_rel = StripPrefixAndTextures(b_canon);
    return !a_rel.empty() && (a_rel == b_rel);
}

} // namespace

std::string TextureCache::MakeAssetCacheKey(std::string_view raw_texture_path, std::string_view asset_dir) {
    std::string key;
    key.reserve(7U + asset_dir.size() + raw_texture_path.size());
    key.append("asset:");
    key.append(asset_dir);
    key.push_back('|');
    key.append(raw_texture_path);
    return key;
}

TextureSourceOrigin TextureCache::ClassifyTextureOrigin(
    const textures::TextureLoader* loader,
    std::string_view resolved_vpath,
    bool loaded_ok) {
    if (!loaded_ok || resolved_vpath.empty()) {
        return TextureSourceOrigin::Original;
    }
    if (textures::LiveTextureOverlay::Global().Contains(resolved_vpath)) {
        return TextureSourceOrigin::LiveUnsaved;
    }
    if (loader && loader->Vfs().IsWorkspaceOverride(resolved_vpath)) {
        return TextureSourceOrigin::ModOverride;
    }
    return TextureSourceOrigin::Original;
}

bool TextureCache::Initialize() {
    if (initialized_) {
        return true;
    }
    if (!initializeOpenGLFunctions()) {
        return false;
    }

    // Контрастная пурпурно-тёмная шахматка 64x64 для не найденных текстур
    textures::RgbaImage checker;
    checker.width = 64;
    checker.height = 64;
    checker.pixels.resize(64 * 64 * 4);
    for (std::uint32_t y = 0; y < 64; ++y) {
        for (std::uint32_t x = 0; x < 64; ++x) {
            const bool odd = (((x / 8) + (y / 8)) & 1U) != 0;
            const std::size_t i = (static_cast<std::size_t>(y) * 64 + x) * 4;
            checker.pixels[i + 0] = odd ? 220 : 35;
            checker.pixels[i + 1] = odd ? 40  : 35;
            checker.pixels[i + 2] = odd ? 200 : 40;
            checker.pixels[i + 3] = 255;
        }
    }
    fallback_tex_ = CreateTextureFromRgba(checker);

    // Белая текстура 1x1 для материалов без привязанного изображения
    textures::RgbaImage white;
    white.width = 1;
    white.height = 1;
    white.pixels = { 215, 215, 220, 255 };
    white_tex_ = CreateTextureFromRgba(white);

    initialized_ = true;
    return true;
}

void TextureCache::ClearTextures() {
    if (!initialized_) {
        return;
    }
    for (const auto& [_, entry] : cache_) {
        if (entry.tex_id != 0 && entry.tex_id != fallback_tex_ && entry.tex_id != white_tex_) {
            glDeleteTextures(1, &entry.tex_id);
        }
    }
    cache_.clear();
}

void TextureCache::Destroy() {
    if (!initialized_) {
        return;
    }
    ClearTextures();
    if (fallback_tex_ != 0) {
        glDeleteTextures(1, &fallback_tex_);
        fallback_tex_ = 0;
    }
    if (white_tex_ != 0) {
        glDeleteTextures(1, &white_tex_);
        white_tex_ = 0;
    }
    initialized_ = false;
}

void TextureCache::UploadRgbaToTexture(GLuint tex_id, const textures::RgbaImage& img) {
    glBindTexture(GL_TEXTURE_2D, tex_id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                 static_cast<GLsizei>(img.width),
                 static_cast<GLsizei>(img.height),
                 0, GL_RGBA, GL_UNSIGNED_BYTE, img.pixels.data());
    glGenerateMipmap(GL_TEXTURE_2D);

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    ApplyFilterParams(tex_id);
    glBindTexture(GL_TEXTURE_2D, 0);
}

GLuint TextureCache::CreateTextureFromRgba(const textures::RgbaImage& img) {
    GLuint tex_id = 0;
    glGenTextures(1, &tex_id);
    UploadRgbaToTexture(tex_id, img);
    return tex_id;
}

void TextureCache::ApplyFilterParams(GLuint tex_id) {
    glBindTexture(GL_TEXTURE_2D, tex_id);
    if (nearest_filtering_) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }
}

void TextureCache::SetNearestFiltering(bool nearest) {
    if (nearest_filtering_ == nearest) {
        return;
    }
    nearest_filtering_ = nearest;
    if (!initialized_) {
        return;
    }
    for (const auto& [_, entry] : cache_) {
        if (entry.tex_id != 0) {
            ApplyFilterParams(entry.tex_id);
        }
    }
    if (fallback_tex_ != 0) {
        ApplyFilterParams(fallback_tex_);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
}

bool TextureCache::EntryMatchesKey(const CachedEntry& entry, const std::string& target_canon) {
    if (target_canon.empty()) {
        return true;
    }
    if (CanonicalPairMatches(entry.resolved_canon, target_canon)) {
        return true;
    }
    const std::string raw_canon = textures::LiveTextureOverlay::CanonicalKey(entry.raw_path);
    if (CanonicalPairMatches(raw_canon, target_canon)) {
        return true;
    }
    if (!entry.asset_dir.empty()) {
        const std::string in_dir = textures::LiveTextureOverlay::CanonicalKey(
            entry.asset_dir + FileNameOnly(entry.raw_path));
        if (CanonicalPairMatches(in_dir, target_canon)) {
            return true;
        }
    }
    return false;
}

GLuint TextureCache::GetOrLoad(
    std::string_view texture_name,
    const textures::TextureLoader* loader,
    bool prefer_hd) {
    if (!initialized_) {
        return 0;
    }

    const std::string key = "world:" + std::string(texture_name);
    if (const auto it = cache_.find(key); it != cache_.end()) {
        return it->second.tex_id;
    }

    GLuint tex_id = fallback_tex_;
    std::string resolved_vpath;
    bool loaded_ok = false;
    if (loader) {
        if (auto img = loader->LoadTexture(texture_name, prefer_hd, true, &resolved_vpath); img && img->Valid()) {
            tex_id = CreateTextureFromRgba(*img);
            loaded_ok = true;
        }
    }

    CachedEntry entry;
    entry.tex_id = tex_id;
    entry.is_world = true;
    entry.loader_prefix = loader ? loader->Prefix() : std::string{};
    entry.raw_path = std::string(texture_name);
    entry.resolved_vpath = resolved_vpath;
    entry.resolved_canon = textures::LiveTextureOverlay::CanonicalKey(resolved_vpath);
    entry.origin = ClassifyTextureOrigin(loader, resolved_vpath, loaded_ok);
    cache_.emplace(key, std::move(entry));
    return tex_id;
}

GLuint TextureCache::GetOrLoadAsset(
    std::string_view raw_texture_path,
    std::string_view asset_dir,
    const textures::TextureLoader* loader,
    bool prefer_hd) {
    if (!initialized_) {
        return 0;
    }
    if (raw_texture_path.empty()) {
        return white_tex_;
    }

    const std::string key = MakeAssetCacheKey(raw_texture_path, asset_dir);
    if (const auto it = cache_.find(key); it != cache_.end()) {
        return it->second.tex_id;
    }

    GLuint tex_id = fallback_tex_;
    std::string resolved_vpath;
    bool loaded_ok = false;
    if (loader) {
        if (!asset_dir.empty()) {
            if (auto asset_img = loader->LoadAssetTexture(raw_texture_path, asset_dir, prefer_hd, true, &resolved_vpath);
                asset_img && asset_img->Valid()) {
                tex_id = CreateTextureFromRgba(*asset_img);
                loaded_ok = true;
            } else if (auto world_img = loader->LoadTexture(raw_texture_path, prefer_hd, true, &resolved_vpath);
                       world_img && world_img->Valid()) {
                tex_id = CreateTextureFromRgba(*world_img);
                loaded_ok = true;
            }
        } else {
            if (auto world_img = loader->LoadTexture(raw_texture_path, prefer_hd, true, &resolved_vpath);
                world_img && world_img->Valid()) {
                tex_id = CreateTextureFromRgba(*world_img);
                loaded_ok = true;
            } else if (auto asset_img = loader->LoadAssetTexture(raw_texture_path, {}, prefer_hd, true, &resolved_vpath);
                       asset_img && asset_img->Valid()) {
                tex_id = CreateTextureFromRgba(*asset_img);
                loaded_ok = true;
            }
        }
    }

    CachedEntry entry;
    entry.tex_id = tex_id;
    entry.is_world = false;
    entry.loader_prefix = loader ? loader->Prefix() : std::string{};
    entry.raw_path = std::string(raw_texture_path);
    entry.asset_dir = std::string(asset_dir);
    entry.resolved_vpath = resolved_vpath;
    entry.resolved_canon = textures::LiveTextureOverlay::CanonicalKey(resolved_vpath);
    entry.origin = ClassifyTextureOrigin(loader, resolved_vpath, loaded_ok);
    cache_.emplace(key, std::move(entry));
    return tex_id;
}

CachedTextureInfo TextureCache::LookupAssetInfo(
    std::string_view raw_texture_path,
    std::string_view asset_dir) const {
    if (raw_texture_path.empty()) {
        return {};
    }
    const std::string key = MakeAssetCacheKey(raw_texture_path, asset_dir);
    if (const auto it = cache_.find(key); it != cache_.end()) {
        return CachedTextureInfo{ it->second.origin, it->second.resolved_vpath };
    }
    return {};
}

TextureCacheRefreshResult TextureCache::RefreshMatchingTextures(
    std::string_view changed_key,
    const textures::TextureLoader* loader,
    bool prefer_hd) {
    TextureCacheRefreshResult res;
    if (!initialized_ || !loader || cache_.empty()) {
        return res;
    }

    const std::string target_canon = textures::LiveTextureOverlay::CanonicalKey(changed_key);
    const std::string& loader_pref = loader->Prefix();

    for (auto& [_, entry] : cache_) {
        if (entry.loader_prefix != loader_pref) {
            continue;
        }
        if (!EntryMatchesKey(entry, target_canon)) {
            continue;
        }

        std::optional<textures::RgbaImage> img;
        std::string resolved_vpath;

        if (entry.is_world) {
            img = loader->LoadTexture(entry.raw_path, prefer_hd, true, &resolved_vpath);
        } else if (!entry.asset_dir.empty()) {
            img = loader->LoadAssetTexture(entry.raw_path, entry.asset_dir, prefer_hd, true, &resolved_vpath);
            if (!img || !img->Valid()) {
                img = loader->LoadTexture(entry.raw_path, prefer_hd, true, &resolved_vpath);
            }
        } else {
            img = loader->LoadTexture(entry.raw_path, prefer_hd, true, &resolved_vpath);
            if (!img || !img->Valid()) {
                img = loader->LoadAssetTexture(entry.raw_path, {}, prefer_hd, true, &resolved_vpath);
            }
        }

        if (img && img->Valid()) {
            entry.resolved_vpath = resolved_vpath;
            entry.resolved_canon = textures::LiveTextureOverlay::CanonicalKey(resolved_vpath);
            entry.origin = ClassifyTextureOrigin(loader, resolved_vpath, true);
            if (entry.tex_id != 0 && entry.tex_id != fallback_tex_ && entry.tex_id != white_tex_) {
                UploadRgbaToTexture(entry.tex_id, *img);
                res.any_updated = true;
            } else {
                entry.tex_id = CreateTextureFromRgba(*img);
                res.any_updated = true;
                res.needs_rebind = true;
            }
        } else if (entry.tex_id != fallback_tex_ && entry.tex_id != white_tex_) {
            if (entry.tex_id != 0) {
                glDeleteTextures(1, &entry.tex_id);
            }
            entry.tex_id = fallback_tex_;
            entry.resolved_vpath.clear();
            entry.resolved_canon.clear();
            entry.origin = TextureSourceOrigin::Original;
            res.any_updated = true;
            res.needs_rebind = true;
        }
    }

    return res;
}

} // namespace dequake::render
