#pragma once

#include "models/ModelTypes.hpp"
#include "models/Q3SkinParser.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dequake::models {

class ModelLoader {
public:
    // Единая точка загрузки: MD2/MD3 -> нативные парсеры, MD5/glTF/FBX/OBJ -> Assimp
    static ModelAsset LoadFromVfs(
        const vfs::VirtualFileSystem& vfs,
        std::string_view virtual_path,
        const ModelLoadOptions& options = {});

    // Переназначает текстуры поверхностей MD3 по загруженному .skin
    static void ApplyQ3Skin(ModelAsset& asset, const Q3SkinMap& skin);

    // Ищет внешние .md5anim для скелетной модели (в той же папке и подпапках)
    static std::vector<std::string> FindExternalMd5Animations(
        const vfs::VirtualFileSystem& vfs,
        std::string_view md5mesh_virtual_path);

    // Загружает конкретный .md5anim поверх .md5mesh через Assimp с сохранением осей/скелета
    static std::optional<AnimationClip> LoadExternalMd5Animation(
        const vfs::VirtualFileSystem& vfs,
        std::string_view md5mesh_virtual_path,
        std::string_view md5anim_virtual_path,
        std::string_view base_prefix = {});

    // Возвращает все поддерживаемые файлы моделей в VFS (для браузера Студии моделей)
    static std::vector<vfs::FileEntry> ListSupportedModels(const vfs::VirtualFileSystem& vfs);
};

} // namespace dequake::models