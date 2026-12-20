#pragma once

#include "config/ResourceConfig.hpp"
#include "vfs/IArchive.hpp"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dequake::vfs {

struct MountReport {
    std::vector<std::string> mounted_sources;
    std::vector<std::string> warnings;
};

class VirtualFileSystem {
public:
    // Последний смонтированный источник имеет наивысший приоритет
    void Mount(std::unique_ptr<IArchive> archive, std::string virtual_prefix = {});
    MountReport MountFromConfig(const config::ResourceConfig& cfg);

    bool Exists(std::string_view path) const;
    std::optional<std::vector<std::byte>> ReadBytes(std::string_view path) const;
    std::optional<std::string> ReadText(std::string_view path) const;

    // Возвращает дедуплицированный список файлов (победитель по приоритету)
    std::vector<FileEntry> ListAll() const;
    std::vector<FileEntry> FindByExtension(std::string_view extension) const;

    static std::string NormalizePath(std::string_view raw_path);

private:
    struct MountedLayer {
        std::unique_ptr<IArchive> archive;
        std::string prefix; // Пусто или оканчивается на '/'
    };

    static std::string NormalizePrefix(std::string_view raw_prefix);
    static std::unique_ptr<IArchive> OpenArchiveByExtension(
        std::string source_id, const std::filesystem::path& file_path);

    std::vector<MountedLayer> layers_;
};

} // namespace dequake::vfs