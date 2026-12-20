#pragma once

#include "vfs/VirtualFileSystem.hpp"

#include <string>
#include <string_view>

#include <assimp/IOSystem.hpp>

namespace dequake::models {

// Адаптер: позволяет Assimp читать модели и их компаньоны (.md5anim, .bin, .mtl)
// напрямую из нашей read-only VirtualFileSystem без распаковки на диск
class AssimpVfsIOSystem final : public Assimp::IOSystem {
public:
    AssimpVfsIOSystem(const vfs::VirtualFileSystem& vfs,
                      std::string base_prefix = {},
                      std::string model_dir = {},
                      std::string md5anim_override = {});

    bool Exists(const char* pFile) const override;
    char getOsSeparator() const override { return '/'; }
    Assimp::IOStream* Open(const char* pFile, const char* pMode = "rb") override;
    void Close(Assimp::IOStream* pFile) override;

    // Нормализует путь с учётом ".", "..", префикса источника и каталога самой модели
    std::string ResolveVirtualPath(std::string_view raw_path) const;

private:
    static std::string CollapseDotSegments(std::string_view normalized_path);

    const vfs::VirtualFileSystem& vfs_;
    std::string base_prefix_;      // Пусто или оканчивается на '/'
    std::string model_dir_;        // Пусто или оканчивается на '/'
    std::string md5anim_override_; // Непустой путь подменяет любой запрашиваемый .md5anim
};

} // namespace dequake::models
