#pragma once

#include "models/ModelTypes.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec3.hpp>

namespace dequake::models {

struct RtcwHeadVariant {
    std::string label;                  // Например, "head.md3" или "head_officer.md3"
    std::string head_mesh_path;         // Полный виртуальный путь в VFS
    std::string attach_tag = "tag_head";
    glm::vec3 head_offset{ 0.0f };
};

struct RtcwAssemblyPlan {
    std::string body_path;              // Полный виртуальный путь к body.mds
    std::vector<RtcwHeadVariant> heads; // Все найденные варианты head*.md3 (приоритетный — первый)
};

class RtcwAssemblyResolver {
public:
    // Проверяет, относится ли файл к RTCW-персонажу (.mds или .md3 рядом с body.mds)
    static bool IsRtcwCharacterPath(
        const vfs::VirtualFileSystem& vfs,
        std::string_view virtual_path);

    // Строит план сборки (тело .mds + список вариантов голов head*.md3)
    static std::optional<RtcwAssemblyPlan> ResolveFrom(
        const vfs::VirtualFileSystem& vfs,
        std::string_view virtual_path);

    // Подбирает естественную стартовую позу (alert_idle / relaxed_idle / stand) вместо death на кадре 0
    static int PickBestIdleClipIndex(const ModelAsset& asset) noexcept;

    // Проверяет наличие тега стыковки (например, "tag_head") среди узлов/тегов модели
    static bool HasTag(const ModelAsset& asset, std::string_view tag_name) noexcept;
};

} // namespace dequake::models