#pragma once

#include "vfs/VirtualFileSystem.hpp"

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dequake::models {

struct PlayerModelInfo {
    std::string name;               // Имя папки модели: "male", "female", "cyborg" и любые кастомные
    std::string model_path;         // Относительный путь Q2: "players/<name>/tris.md2"
    std::string default_skin;       // Формат "<name>/<stem>", напр. "female/athena"
    std::string default_weapon;     // Относительный путь Q2: "players/<name>/w_machinegun.md2"
    std::vector<std::string> skins; // Все найденные скины в формате "<name>/<stem>"
    std::vector<std::string> weapons; // Все найденные VWeap: "players/<name>/w_*.md2" / "weapon.md2"
};

class PlayerModelCatalog {
public:
    static PlayerModelCatalog BuildFromVfs(const vfs::VirtualFileSystem& vfs);

    // Ищет текстуру скина рядом с tris.md2 (если preferred_skin_stem задан — сначала ищет его)
    static std::string FindSkinTexturePath(
        const vfs::VirtualFileSystem& vfs,
        std::string_view model_virtual_path,
        std::string_view preferred_skin_stem = {});

    // Возвращает имя базового скина для стандартных моделей Q2 (или само имя папки для кастомных)
    static std::string DefaultSkinStemForModel(std::string_view model_name);

    const std::vector<PlayerModelInfo>& Models() const noexcept { return models_; }
    const PlayerModelInfo* FindByName(std::string_view name) const noexcept;
    bool Empty() const noexcept { return models_.empty(); }
    void Clear() noexcept;

private:
    std::vector<PlayerModelInfo> models_;
    std::unordered_map<std::string, std::size_t> index_by_name_;
};

} // namespace dequake::models