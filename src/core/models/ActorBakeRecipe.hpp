#pragma once

#include "models/ModelTypes.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec3.hpp>

namespace dequake::models {

enum class ActorAnimSlot : std::uint8_t {
    Stand = 0,
    Walk,
    Run,
    Attack,
    Pain1,
    Pain2,
    Death1,
    Death2,
    Count
};

constexpr std::size_t kActorAnimSlotCount = static_cast<std::size_t>(ActorAnimSlot::Count);

enum class ActorWeaponExportMode : std::uint8_t {
    BakeIntoBody = 0, // Впечь оружие в единый меш (100% совпадение с руками)
    SeparateVWeap,    // Экспортировать отдельным синхронным weapon.md2 (model2)
    None              // Экспортировать безоружного NPC
};

enum class ActorSkinFormat : std::uint8_t {
    Png = 0, // Компактный PNG (~0.3–1.2 МБ) — нативно в Remaster (Kex), Q2RTX, Q2PRO, Yamagi
    TgaRle   // Сжатый RLE 24-bit TGA — универсальный фоллбэк
};

std::string_view ActorAnimSlotKey(ActorAnimSlot slot) noexcept;
std::string_view ActorAnimSlotLabel(ActorAnimSlot slot) noexcept;
int DefaultFrameCountForSlot(ActorAnimSlot slot) noexcept;
bool DefaultLoopForSlot(ActorAnimSlot slot) noexcept;

std::string_view ActorWeaponExportModeName(ActorWeaponExportMode mode) noexcept;
ActorWeaponExportMode ParseActorWeaponExportMode(std::string_view raw) noexcept;

std::string_view ActorSkinFormatName(ActorSkinFormat fmt) noexcept;
ActorSkinFormat ParseActorSkinFormat(std::string_view raw) noexcept;

struct BakedSlotMapping {
    std::string primary_clip; // Имя клипа в слоте Primary (или имя .md5anim для Q4)
    std::string upper_clip;   // Имя клипа в слоте Upper (для двухчастных моделей Q3)
    int target_frames = 8;    // Сколько кадров запечь в итоговый .md2
    int fps = 10;             // Целевая частота воспроизведения в Quake II
    int fire_frame = -1;      // Относительный кадр выстрела (для Attack)
    bool loop = true;
};

// Дополнительный скин (skinnum = 1, 2, ...) для мультискинового запечённого tris.md2
struct ActorSkinVariant {
    std::string name;              // Метка варианта ("red", "officer", "wounded" и т.д.)
    std::string primary_skin_path; // Пусто -> использовать базовый primary_skin_path рецепта
    std::string upper_skin_path;
    std::string head_skin_path;
    std::string weapon_skin_path;
    glm::vec3 tint_rgb{ 1.0f, 1.0f, 1.0f }; // Цветовой множитель атласа (1,1,1 = без перекраски)
    float saturation = 1.0f;                // Насыщенность (0.0..2.0; 1.0 = оригинал)
};

struct Q2CalibrationEstimate {
    float scale = 1.0f;
    float z_offset = 0.0f;
};

struct ActorBakeRecipe {
    static constexpr int kSchemaVersion = 2;
    static constexpr int kMd2MaxVertices = 2048;
    static constexpr int kMd2MaxTriangles = 4096;
    static constexpr float kQ2TargetActorHeight = 55.0f;

    std::string actor_id;
    std::string display_name;

    // Исходные ассеты сборки в VFS
    std::string primary_path;
    std::string upper_path;
    std::string head_path;
    std::string weapon_path;

    // Применённые .skin (Q3 / RTCW) для базового скина (skinnum = 0)
    std::string primary_skin_path;
    std::string upper_skin_path;
    std::string head_skin_path;
    std::string weapon_skin_path;

    // Дополнительные папки VFS для поиска скинов и оружия (сохраняются и в actor.dqmodel.json)
    std::vector<std::string> extra_skin_dirs;
    std::vector<std::string> extra_weapon_dirs;

    // Дополнительные скины (skinnum = 1..N) для одного tris.md2
    std::vector<ActorSkinVariant> skin_variants;

    // Параметры стыковки слотов
    std::string head_joint;
    glm::vec3 head_offset{ 0.0f };
    std::string weapon_joint;
    glm::vec3 weapon_offset{ 0.0f };

    // Калибровка под эталонный бокс Q2 ([-16,-16,-24] .. [16,16,32])
    float scale = 1.0f;
    float z_offset = 0.0f;
    float yaw_offset_deg = 0.0f;
    float studio_floor_z = -24.0f;

    // Параметры запекания MD2 и атласа
    ActorWeaponExportMode weapon_mode = ActorWeaponExportMode::BakeIntoBody;
    ActorSkinFormat skin_format = ActorSkinFormat::Png;
    bool export_md5 = true; // Параллельно запекать md5/tris.md5mesh + md5/tris.md5anim (включено по умолчанию)
    int tessellation_level = 0; // 0 = Off, 1 = 1x (4x tris), 2 = 2x (16x tris) Curved PN-Triangles
    int atlas_size = 1024;
    int max_vertices = kMd2MaxVertices;

    std::array<BakedSlotMapping, kActorAnimSlotCount> anims;

    ActorBakeRecipe();

    static std::string SuggestActorId(std::string_view primary_virtual_path);

    static Q2CalibrationEstimate EstimateQ2Calibration(
        const glm::vec3& assembled_min,
        const glm::vec3& assembled_max,
        float studio_floor_z) noexcept;

    void AutoFillAnimations(
        const ModelAsset& primary,
        const ModelAsset* upper = nullptr);

    static std::string PickBestExternalMd5Anim(
        ActorAnimSlot slot,
        const std::vector<std::string>& md5anim_paths,
        const std::vector<std::string>& avoid_paths = {});

    int TotalBakedFrames() const noexcept;

    static ActorBakeRecipe LoadFromFile(const std::filesystem::path& file_path);
    void SaveToFile(const std::filesystem::path& file_path) const;
};

} // namespace dequake::models
