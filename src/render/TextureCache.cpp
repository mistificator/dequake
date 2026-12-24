#include "TextureCache.hpp"

#include <vector>

namespace dequake::render {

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
    for (const auto& [_, tex_id] : cache_) {
        if (tex_id != 0 && tex_id != fallback_tex_ && tex_id != white_tex_) {
            glDeleteTextures(1, &tex_id);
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

GLuint TextureCache::CreateTextureFromRgba(const textures::RgbaImage& img) {
    GLuint tex_id = 0;
    glGenTextures(1, &tex_id);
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
    for (const auto& [_, tex_id] : cache_) {
        if (tex_id != 0) {
            ApplyFilterParams(tex_id);
        }
    }
    if (fallback_tex_ != 0) {
        ApplyFilterParams(fallback_tex_);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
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
        return it->second;
    }

    GLuint tex_id = fallback_tex_;
    if (loader) {
        if (auto img = loader->LoadTexture(texture_name, prefer_hd); img && img->Valid()) {
            tex_id = CreateTextureFromRgba(*img);
        }
    }

    cache_[key] = tex_id;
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

    std::string key;
    key.reserve(7 + asset_dir.size() + raw_texture_path.size());
    key.append("asset:");
    key.append(asset_dir);
    key.push_back('|');
    key.append(raw_texture_path);

    if (const auto it = cache_.find(key); it != cache_.end()) {
        return it->second;
    }

    GLuint tex_id = fallback_tex_;
    if (loader) {
        if (auto img = loader->LoadTexture(raw_texture_path, prefer_hd); img && img->Valid()) {
            tex_id = CreateTextureFromRgba(*img);
        } else if (auto asset_img = loader->LoadAssetTexture(raw_texture_path, {}, prefer_hd);
                   asset_img && asset_img->Valid()) {
            tex_id = CreateTextureFromRgba(*asset_img);
        }
    }

    cache_[key] = tex_id;
    return tex_id;
}

} // namespace dequake::render
