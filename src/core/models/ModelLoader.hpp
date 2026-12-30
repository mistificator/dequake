#pragma once

#include "models/ModelTypes.hpp"
#include "models/Q3SkinParser.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dequake::models {

struct ModelSearchDirs {
    std::vector<std::string> skin_dirs;   // Нормализованные каталоги VFS с '/' на конце
    std::vector<std::string> weapon_dirs; // Нормализованные каталоги VFS с '/' на конце
};

class ModelLoader {
public:
    static ModelAsset LoadFromVfs(
        const vfs::VirtualFileSystem& vfs,
        std::string_view virtual_path,
        const ModelLoadOptions& options = {});

    static void ApplyQ3Skin(ModelAsset& asset, const Q3SkinMap& skin);

    // Путь к actor.dqmodel.json (в папке модели или в ../ при размещении в подпапке md5/)
    static std::string ResolveManifestVirtualPath(
        const vfs::VirtualFileSystem& vfs,
        std::string_view model_virtual_path);

    // Возвращает внешние каталоги поиска скинов и оружия для модели
    // (из actor.dqmodel.json или с авто-наследованием из *.dqrecipe.json)
    static ModelSearchDirs ResolveExternalSearchDirs(
        const vfs::VirtualFileSystem& vfs,
        std::string_view model_virtual_path);

    // Сохраняет extra_skin_dirs / extra_weapon_dirs в <workspace>/<...>/actor.dqmodel.json,
    // не затирая остальные поля существующего манифеста
    static bool SaveExternalSearchDirs(
        const std::filesystem::path& workspace_output_dir,
        std::string_view model_virtual_path,
        const ModelSearchDirs& dirs,
        const vfs::VirtualFileSystem* vfs = nullptr,
        std::string* out_error = nullptr);

    // Универсальный поиск скинов модели: .skin (Q3/RTCW), встроенные + папка (MD2), папка, ../ (MD5) и extra_skin_dirs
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
