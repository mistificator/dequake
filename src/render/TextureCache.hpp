#pragma once

#include "textures/TextureLoader.hpp"

#include <string>
#include <string_view>
#include <unordered_map>

#include <QOpenGLFunctions_4_5_Core>

namespace dequake::render {

class TextureCache : protected QOpenGLFunctions_4_5_Core {
public:
    TextureCache() = default;
    ~TextureCache() = default;

    bool Initialize();
    void ClearTextures();
    void Destroy();

    // Текстуры мира Quake II (из каталога textures/)
    GLuint GetOrLoad(std::string_view texture_name,
                     const textures::TextureLoader* loader,
                     bool prefer_hd);

    // Скины и текстуры моделей по произвольному пути VFS (.pcx/.tga/.png/.jpg/.wal)
    GLuint GetOrLoadAsset(std::string_view raw_texture_path,
                          std::string_view asset_dir,
                          const textures::TextureLoader* loader,
                          bool prefer_hd);

    GLuint FallbackTexture() const noexcept { return fallback_tex_; }
    GLuint WhiteTexture() const noexcept { return white_tex_; }
    void SetNearestFiltering(bool nearest);

private:
    GLuint CreateTextureFromRgba(const textures::RgbaImage& img);
    void ApplyFilterParams(GLuint tex_id);

    bool initialized_ = false;
    bool nearest_filtering_ = false;
    GLuint fallback_tex_ = 0;
    GLuint white_tex_ = 0;
    std::unordered_map<std::string, GLuint> cache_;
};

} // namespace dequake::render
