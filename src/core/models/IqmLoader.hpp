#pragma once

#include "models/ModelTypes.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace dequake::models {

// Нативный загрузчик бинарных моделей Inter-Quake Model (.iqm, версии 1 и 2).
// Сохраняет точные нормали вершин, тангенты, веса костей и скелетные клипы без потерь.
class IqmLoader {
public:
    static ModelAsset Parse(
        std::span<const std::byte> data,
        std::string source_virtual_path = {});

    static ModelAsset LoadFromVfs(
        const vfs::VirtualFileSystem& vfs,
        std::string_view virtual_path);
};

} // namespace dequake::models