#pragma once

#include "models/ModelTypes.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <string>
#include <vector>

namespace dequake::models {

struct WeaponAttachmentOption {
    std::string label;              // Отображаемое имя в выпадающем списке Model Studio
    std::string mesh_path;          // Полный виртуальный путь модели оружия в VFS
    std::string attach_joint;       // Тег/кость крепления ("tag_weapon", "r_hand", ...) или пусто для Q2 VWeap
    bool sync_with_primary = false; // true: оружие в координатах тела (Q2 VWeap w_*.md2 / weapon.md2), синхронизировать клип
};

// Поиск совместимого оружия в VFS для модели, открытой в Model Studio (Q2 VWeap, Q3, RTCW, Q4, Dequake).
class WeaponCatalog {
public:
    static std::vector<WeaponAttachmentOption> FindWeaponsForModel(
        const vfs::VirtualFileSystem& vfs,
        const ModelAsset& primary,
        const ModelAsset* upper = nullptr);

    // Индекс рекомендуемого оружия для Auto-Assemble (-1 если автовыбор не требуется)
    static int PickDefaultWeaponIndex(
        const ModelAsset& primary,
        const std::vector<WeaponAttachmentOption>& options) noexcept;
};

} // namespace dequake::models