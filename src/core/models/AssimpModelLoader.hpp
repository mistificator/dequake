#pragma once

#include "models/ModelTypes.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <string_view>

namespace dequake::models {

class AssimpModelLoader {
public:
    static ModelFormat DetectFormatFromPath(std::string_view virtual_path) noexcept;

    static ModelAsset LoadFromVfs(
        const vfs::VirtualFileSystem& vfs,
        std::string_view virtual_path,
        const ModelLoadOptions& options = {});
};

} // namespace dequake::models
