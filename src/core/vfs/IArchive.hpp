#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dequake::vfs {

struct FileEntry {
    std::string virtual_path; // Нормализованный путь: lowercase, разделитель '/'
    std::uint64_t size = 0;
    std::string source_id;    // Идентификатор архива/папки-источника
};

// Строго read-only интерфейс источника ресурсов
class IArchive {
public:
    virtual ~IArchive() = default;

    virtual std::string_view SourceId() const noexcept = 0;
    virtual bool Contains(std::string_view normalized_path) const = 0;
    virtual std::optional<std::vector<std::byte>> ReadFile(std::string_view normalized_path) const = 0;
    virtual void EnumerateFiles(std::vector<FileEntry>& out) const = 0;
};

} // namespace dequake::vfs