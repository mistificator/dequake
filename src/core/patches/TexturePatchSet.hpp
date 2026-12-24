#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include <glm/vec3.hpp>

namespace dequake::patches {

struct TextureRemapRule {
    // Имя Q2-текстуры (напр. "e1u1/metal1_1") ИЛИ полный VFS-путь (напр. "q3/textures/base_wall/metal.jpg")
    std::string target_texture;
    glm::vec3 tint_rgb{ 1.0f, 1.0f, 1.0f };
    float saturation = 1.0f;

    bool HasColorGrade() const noexcept;
    bool IsEffective() const noexcept { return !target_texture.empty() || HasColorGrade(); }
};

struct FaceTextureOverride {
    int face_index = -1;
    std::string original_texture; // Информационно (для читаемости JSON)
    std::string target_texture;   // Пусто -> меняем только UV/флаги/оттенок исходной текстуры
    glm::vec3 tint_rgb{ 1.0f, 1.0f, 1.0f };
    float saturation = 1.0f;
    float shift_s = 0.0f;
    float shift_t = 0.0f;
    float scale_s = 1.0f;
    float scale_t = 1.0f;
    std::optional<std::uint32_t> flags_override;

    bool HasColorGrade() const noexcept;
    bool HasUvAdjustment() const noexcept;
    bool IsEffective() const noexcept {
        return !target_texture.empty() || HasColorGrade() || HasUvAdjustment() || flags_override.has_value();
    }
};

enum class TexturePatchLayer : std::uint8_t {
    None = 0,
    GlobalRemap,
    MapRemap,
    FaceOverride
};

struct ResolvedFaceSurface {
    TexturePatchLayer layer = TexturePatchLayer::None;
    std::string effective_texture;
    glm::vec3 tint_rgb{ 1.0f, 1.0f, 1.0f };
    float saturation = 1.0f;
    float shift_s = 0.0f;
    float shift_t = 0.0f;
    float scale_s = 1.0f;
    float scale_t = 1.0f;
    std::optional<std::uint32_t> flags_override;

    bool IsPatched() const noexcept { return layer != TexturePatchLayer::None; }
};

// Слой 1: глобальная таблица замены текстур на всю кампанию (texture_remap.json)
class GlobalTextureRemapRules {
public:
    static constexpr int kSchemaVersion = 1;

    static GlobalTextureRemapRules LoadFromFile(const std::filesystem::path& file_path);
    void SaveToFile(const std::filesystem::path& file_path) const;

    void SetRule(std::string_view original_texture, TextureRemapRule rule);
    void RemoveRule(std::string_view original_texture);
    const TextureRemapRule* FindRule(std::string_view original_texture) const noexcept;

    void Clear() noexcept { rules_.clear(); }
    bool HasRules() const noexcept { return !rules_.empty(); }
    const std::map<std::string, TextureRemapRule>& Rules() const noexcept { return rules_; }

private:
    static std::string NormalizeTexKey(std::string_view raw);
    std::map<std::string, TextureRemapRule> rules_;
};

// Слой 2: карточный и поштучный патч текстур уровня (maps/<map>.texoverride.json)
class MapTextureOverridePatch {
public:
    static constexpr int kSchemaVersion = 1;

    std::string map_name;
    std::string source_virtual_path;

    static MapTextureOverridePatch LoadFromFile(const std::filesystem::path& file_path);
    void SaveToFile(const std::filesystem::path& file_path) const;

    void SetMapRemap(std::string_view original_texture, TextureRemapRule rule);
    void RemoveMapRemap(std::string_view original_texture);
    const TextureRemapRule* FindMapRemap(std::string_view original_texture) const noexcept;

    void SetFaceOverride(int face_index, FaceTextureOverride ov);
    void RemoveFaceOverride(int face_index);
    const FaceTextureOverride* FindFaceOverride(int face_index) const noexcept;

    // Разрешает итоговую текстуру и UV-параметры грани (Приоритет: Face -> Map -> Global -> Original)
    ResolvedFaceSurface ResolveForFace(
        int face_index,
        std::string_view original_texture,
        const GlobalTextureRemapRules* global_rules = nullptr) const;

    void Clear() noexcept;
    bool HasChanges() const noexcept { return !map_remaps_.empty() || !face_overrides_.empty(); }

    const std::map<std::string, TextureRemapRule>& MapRemaps() const noexcept { return map_remaps_; }
    const std::map<int, FaceTextureOverride>& FaceOverrides() const noexcept { return face_overrides_; }

private:
    static std::string NormalizeTexKey(std::string_view raw);
    std::map<std::string, TextureRemapRule> map_remaps_;
    std::map<int, FaceTextureOverride> face_overrides_;
};

} // namespace dequake::patches