#pragma once

#include "textures/TextureLoader.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

#include <QOpenGLFunctions_4_5_Core>

namespace dequake::render {

enum class TextureSourceOrigin : std::uint8_t {
    Original = 0,
    ModOverride = 1,
    LiveUnsaved = 2
};

struct CachedTextureInfo {
    TextureSourceOrigin origin = TextureSourceOrigin::Original;
    std::string resolved_vpath;
};

struct TextureCacheRefreshResult {
    bool any_updated = false;
    bool needs_rebind = false; // true только если сменился GLuint (напр. fallback <-> валидная текстура)
};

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

    // Возвращает фактический путь и источник (Original / MOD / LIVE) загруженной текстуры модели
    CachedTextureInfo LookupAssetInfo(std::string_view raw_texture_path,
                                      std::string_view asset_dir) const;

    // Точечно перезаливает GPU-текстуры, совпавшие с changed_key (или все, если changed_key пустой),
    // без пересоздания VBO/EBO и без потери остальных текстур кэша
    TextureCacheRefreshResult RefreshMatchingTextures(
        std::string_view changed_key,
        const textures::TextureLoader* loader,
        bool prefer_hd);

    GLuint FallbackTexture() const noexcept { return fallback_tex_; }
    GLuint WhiteTexture() const noexcept { return white_tex_; }
    void SetNearestFiltering(bool nearest);

private:
    struct CachedEntry {
        GLuint tex_id = 0;
        bool is_world = false;
        std::string loader_prefix;
        std::string raw_path;
        std::string asset_dir;
        std::string resolved_vpath;
        std::string resolved_canon;
        TextureSourceOrigin origin = TextureSourceOrigin::Original;
    };

    static std::string MakeAssetCacheKey(std::string_view raw_texture_path, std::string_view asset_dir);
    static bool EntryMatchesKey(const CachedEntry& entry, const std::string& target_canon);
    static TextureSourceOrigin ClassifyTextureOrigin(
        const textures::TextureLoader* loader,
        std::string_view resolved_vpath,
        bool loaded_ok);

    GLuint CreateTextureFromRgba(const textures::RgbaImage& img);
    void UploadRgbaToTexture(GLuint tex_id, const textures::RgbaImage& img);
    void ApplyFilterParams(GLuint tex_id);

    bool initialized_ = false;
    bool nearest_filtering_ = false;
    GLuint fallback_tex_ = 0;
    GLuint white_tex_ = 0;
    std::unordered_map<std::string, CachedEntry> cache_;
};

} // namespace dequake::render
