#pragma once

#include "models/ModelTypes.hpp"
#include "models/RtcwAnimConfig.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace dequake::models {

class MdsLoader {
public:
    static ModelAsset Parse(
        std::span<const std::byte> data,
        std::string source_virtual_path = {},
        const RtcwAnimConfig* anim_cfg = nullptr);

    static ModelAsset LoadFromVfs(
        const vfs::VirtualFileSystem& vfs,
        std::string_view virtual_path,
        bool load_wolfanim_cfg = true);
};

} // namespace dequake::models