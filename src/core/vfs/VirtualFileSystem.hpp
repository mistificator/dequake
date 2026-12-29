#pragma once

#include "config/ResourceConfig.hpp"
#include "vfs/IArchive.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dequake::vfs {

struct MountReport {
    std::vector<std::string> mounted_sources;
    std::vector<std::string> warnings;
};

class VirtualFileSystem {
public:
    // Последний смонтированный источник имеет наивысший приоритет
    void Mount(std::unique_ptr<IArchive> archive, std::string virtual_prefix = {}, std::string layer_tag = {});
    MountReport MountFromConfig(const config::ResourceConfig& cfg);

    // Монтирует (или обновляет на месте без пересборки архивов) динамическую папку поверх всех слоёв
    bool MountOrRefreshDirectory(
        std::string layer_tag,
        const std::filesystem::path& dir_path,
        std::string virtual_prefix = {});

    bool Exists(std::string_view path) const;
    std::string FindMountPrefix(std::string_view path) const;

    // Возвращает tag самого верхнего слоя, содержащего path (напр. "workspace"), или пустую строку
    std::string FindSourceLayerTag(std::string_view path) const;
    bool IsFromLayer(std::string_view path, std::string_view layer_tag) const;
    bool ExistsInLayer(std::string_view path, std::string_view layer_tag) const;
    bool IsWorkspaceOverride(std::string_view path) const { return IsFromLayer(path, "workspace"); }

    std::optional<std::vector<std::byte>> ReadBytes(std::string_view path) const;
    std::optional<std::string> ReadText(std::string_view path) const;

    // Кэшированный отсортированный список всех файлов (победители по приоритету слоёв)
    const std::vector<FileEntry>& ListAll() const;

    // Быстрый поиск по расширению (использует индекс по расширениям)
    std::vector<FileEntry> FindByExtension(std::string_view extension) const;

    // Быстрый поиск внутри каталога через std::lower_bound — O(log N + K)
    std::vector<FileEntry> FindInDirectory(
        std::string_view dir_prefix,
        std::string_view extension = {},
        bool recursive = false) const;

    static std::string NormalizePath(std::string_view raw_path);

private:
    struct MountedLayer {
        std::string tag; // Опциональный тег для точечного обновления слоя (напр. "workspace")
        std::unique_ptr<IArchive> archive;
        std::string prefix; // Пусто или оканчивается на '/'
    };

    void EnsureIndexBuilt() const;

    static std::string NormalizePrefix(std::string_view raw_prefix);
    static std::string ExtractExtensionLower(std::string_view normalized_path);
    static std::unique_ptr<IArchive> OpenArchiveByExtension(
        std::string source_id, const std::filesystem::path& file_path);

    std::vector<MountedLayer> layers_;

    // Кэш индекса (сбрасывается при Mount / MountOrRefreshDirectory)
    mutable bool index_dirty_ = true;
    mutable std::vector<FileEntry> cached_files_;
    mutable std::unordered_map<std::string, std::vector<std::size_t>> ext_index_;
};

} // namespace dequake::vfs
