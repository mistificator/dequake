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
    static ModelAsset LoadFromVfs(
        const vfs::VirtualFileSystem& vfs,
        std::string_view virtual_path,
        const ModelLoadOptions& options = {});

    static void ApplyQ3Skin(ModelAsset& asset, const Q3SkinMap& skin);

    // Универсальный поиск скинов модели: .skin (Q3/RTCW), встроенные + папка (MD2), папка и ../ (Q2 Remaster MD5)
    static std::vector<Q3SkinOption> FindSkinOptions(
        const vfs::VirtualFileSystem& vfs,
        const ModelAsset& asset);

    // Применяет выбранный вариант скина (.skin файл или прямую текстуру .png/.tga/.pcx/.jpg/.dds)
    static bool ApplySkinOption(
        const vfs::VirtualFileSystem& vfs,
        ModelAsset& asset,
        std::string_view skin_virtual_path);

    // Находит все внешние .md5anim в каталоге модели .md5mesh (и подкаталогах)
    static std::vector<std::string> FindExternalMd5Animations(
        const vfs::VirtualFileSystem& vfs,
        std::string_view md5mesh_virtual_path);

    // Загружает конкретный .md5anim поверх .md5mesh и возвращает готовый AnimationClip
    static std::optional<AnimationClip> LoadExternalMd5Animation(
        const vfs::VirtualFileSystem& vfs,
        std::string_view md5mesh_virtual_path,
        std::string_view md5anim_virtual_path,
        std::string_view base_prefix = {});

    // Возвращает отсортированный список всех поддерживаемых моделей в VFS
    static std::vector<vfs::FileEntry> ListSupportedModels(const vfs::VirtualFileSystem& vfs);
};

} // namespace dequake::models
