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
    SeparateVWeap,    // Экспортировать отдельным синхронным w_weapon.md2 (model2)
    None              // Экспортировать безоружного NPC
};

std::string_view ActorAnimSlotKey(ActorAnimSlot slot) noexcept;
std::string_view ActorAnimSlotLabel(ActorAnimSlot slot) noexcept;
int DefaultFrameCountForSlot(ActorAnimSlot slot) noexcept;
bool DefaultLoopForSlot(ActorAnimSlot slot) noexcept;

std::string_view ActorWeaponExportModeName(ActorWeaponExportMode mode) noexcept;
ActorWeaponExportMode ParseActorWeaponExportMode(std::string_view raw) noexcept;

struct BakedSlotMapping {
    std::string primary_clip; // Имя клипа в слоте Primary (или имя .md5anim для Q4)
    std::string upper_clip;   // Имя клипа в слоте Upper (для двухчастных моделей Q3)
    int target_frames = 8;    // Сколько кадров запечь в итоговый .md2
    int fps = 10;             // Целевая частота воспроизведения в Quake II
    int fire_frame = -1;      // Относительный кадр выстрела (для Attack)
    bool loop = true;
};

struct Q2CalibrationEstimate {
    float scale = 1.0f;
    float z_offset = 0.0f;
};

struct ActorBakeRecipe {
    static constexpr int kSchemaVersion = 1;
    static constexpr int kMd2MaxVertices = 2048;
    static constexpr int kMd2MaxTriangles = 4096;
    static constexpr float kQ2TargetActorHeight = 55.0f; // Вписывается в хитбокс Q2 32x32x56 без клиппинга макушки

    std::string actor_id;
    std::string display_name;

    // Исходные ассеты сборки в VFS
    std::string primary_path;
    std::string upper_path;
    std::string head_path;
    std::string weapon_path;

    // Применённые .skin (Q3 / RTCW)
    std::string primary_skin_path;
    std::string upper_skin_path;
    std::string head_skin_path;
    std::string weapon_skin_path;

    // Параметры стыковки слотов
    std::string head_joint;
    glm::vec3 head_offset{ 0.0f };
    std::string weapon_joint;
    glm::vec3 weapon_offset{ 0.0f };

    // Калибровка под эталонный бокс Q2 ([-16,-16,-24] .. [16,16,32])
    float scale = 1.0f;
    float z_offset = 0.0f;
    float yaw_offset_deg = 0.0f;
    float studio_floor_z = -24.0f; // Текущий уровень пола в ModelViewportWidget (-24 или 0)

    // Параметры запекания MD2 и атласа
    ActorWeaponExportMode weapon_mode = ActorWeaponExportMode::BakeIntoBody;
    int atlas_size = 1024;
    int max_vertices = kMd2MaxVertices;

    std::array<BakedSlotMapping, kActorAnimSlotCount> anims;

    ActorBakeRecipe();

    // Подбирает осмысленный идентификатор (например, "rtcw_deathshead1", "q3_sarge", "q4_marine")
    static std::string SuggestActorId(std::string_view primary_virtual_path);

    // Вычисляет масштаб и Z-сдвиг для выравнивания сборки внутри эталонного бокса Quake II
    static Q2CalibrationEstimate EstimateQ2Calibration(
        const glm::vec3& assembled_min,
        const glm::vec3& assembled_max,
        float studio_floor_z) noexcept;

    // Автоматически заполняет 8 игровых состояний по загруженным клипам (Q3 / RTCW / Q4 / Q2)
    void AutoFillAnimations(
        const ModelAsset& primary,
        const ModelAsset* upper = nullptr);

    // Подбирает лучший внешний .md5anim из каталога Quake 4 для указанного состояния
    static std::string PickBestExternalMd5Anim(
        ActorAnimSlot slot,
        const std::vector<std::string>& md5anim_paths,
        const std::vector<std::string>& avoid_paths = {});

    int TotalBakedFrames() const noexcept;

    static ActorBakeRecipe LoadFromFile(const std::filesystem::path& file_path);
    void SaveToFile(const std::filesystem::path& file_path) const;
};

} // namespace dequake::models