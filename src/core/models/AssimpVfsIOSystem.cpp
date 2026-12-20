#include "models/AssimpVfsIOSystem.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include <assimp/IOStream.hpp>

namespace dequake::models {

namespace {

std::string EnsureTrailingSlash(std::string p) {
    p = vfs::VirtualFileSystem::NormalizePath(p);
    if (!p.empty()) {
        p.push_back('/');
    }
    return p;
}

bool IsWriteMode(const char* mode) noexcept {
    if (!mode) {
        return false;
    }
    for (const char* p = mode; *p != '\0'; ++p) {
        if (*p == 'w' || *p == 'a' || *p == '+') {
            return true;
        }
    }
    return false;
}

class VfsIOStream final : public Assimp::IOStream {
public:
    explicit VfsIOStream(std::vector<std::byte> data)
        : data_(std::move(data)) {}

    std::size_t Read(void* pvBuffer, std::size_t pSize, std::size_t pCount) override {
        if (!pvBuffer || pSize == 0 || pCount == 0 || pos_ >= data_.size()) {
            return 0;
        }
        const std::size_t avail_items = (data_.size() - pos_) / pSize;
        const std::size_t to_read = std::min(pCount, avail_items);
        if (to_read == 0) {
            return 0;
        }
        const std::size_t byte_count = to_read * pSize;
        std::memcpy(pvBuffer, data_.data() + pos_, byte_count);
        pos_ += byte_count;
        return to_read;
    }

    std::size_t Write(const void* /*pvBuffer*/, std::size_t /*pSize*/, std::size_t /*pCount*/) override {
        return 0; // VFS строго read-only
    }

    aiReturn Seek(std::size_t pOffset, aiOrigin pOrigin) override {
        const auto size_i64 = static_cast<std::int64_t>(data_.size());
        const auto off_i64 = static_cast<std::int64_t>(pOffset);
        std::int64_t target = 0;

        switch (pOrigin) {
        case aiOrigin_SET:
            target = off_i64;
            break;
        case aiOrigin_CUR:
            target = static_cast<std::int64_t>(pos_) + off_i64;
            break;
        case aiOrigin_END:
            target = size_i64 + off_i64;
            break;
        default:
            return aiReturn_FAILURE;
        }

        if (target < 0 || target > size_i64) {
            return aiReturn_FAILURE;
        }
        pos_ = static_cast<std::size_t>(target);
        return aiReturn_SUCCESS;
    }

    std::size_t Tell() const override { return pos_; }
    std::size_t FileSize() const override { return data_.size(); }
    void Flush() override {}

private:
    std::vector<std::byte> data_;
    std::size_t pos_ = 0;
};

} // namespace

AssimpVfsIOSystem::AssimpVfsIOSystem(
    const vfs::VirtualFileSystem& vfs,
    std::string base_prefix,
    std::string model_dir,
    std::string md5anim_override)
    : vfs_(vfs)
    , base_prefix_(EnsureTrailingSlash(std::move(base_prefix)))
    , model_dir_(EnsureTrailingSlash(std::move(model_dir)))
    , md5anim_override_(vfs::VirtualFileSystem::NormalizePath(md5anim_override)) {}

std::string AssimpVfsIOSystem::CollapseDotSegments(std::string_view normalized_path) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;

    while (start <= normalized_path.size()) {
        const std::size_t slash = normalized_path.find('/', start);
        const std::size_t len = (slash == std::string_view::npos)
                                    ? (normalized_path.size() - start)
                                    : (slash - start);
        const std::string_view seg = normalized_path.substr(start, len);

        if (seg == "..") {
            if (!parts.empty()) {
                parts.pop_back();
            }
        } else if (!seg.empty() && seg != ".") {
            parts.push_back(seg);
        }

        if (slash == std::string_view::npos) {
            break;
        }
        start = slash + 1;
    }

    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) {
            out.push_back('/');
        }
        out.append(parts[i]);
    }
    return out;
}

std::string AssimpVfsIOSystem::ResolveVirtualPath(std::string_view raw_path) const {
    const std::string raw_norm = vfs::VirtualFileSystem::NormalizePath(raw_path);
    if (raw_norm.empty()) {
        return {};
    }

    if (!md5anim_override_.empty() && raw_norm.ends_with(".md5anim")) {
        if (vfs_.Exists(md5anim_override_)) {
            return md5anim_override_;
        }
    }

    // 1. Точный путь в VFS
    const std::string direct = CollapseDotSegments(raw_norm);
    if (!direct.empty() && vfs_.Exists(direct)) {
        return direct;
    }

    // 2. Относительно каталога открываемой модели (сначала склеиваем, потом сворачиваем "..")
    if (!model_dir_.empty()) {
        const std::string relative = CollapseDotSegments(model_dir_ + raw_norm);
        if (!relative.empty() && vfs_.Exists(relative)) {
            return relative;
        }
    }

    // 3. Относительно корня смонтированного источника
    if (!base_prefix_.empty() && !raw_norm.starts_with(base_prefix_)) {
        const std::string with_prefix = CollapseDotSegments(base_prefix_ + raw_norm);
        if (!with_prefix.empty() && vfs_.Exists(with_prefix)) {
            return with_prefix;
        }
    }

    return direct;
}

bool AssimpVfsIOSystem::Exists(const char* pFile) const {
    if (!pFile || *pFile == '\0') {
        return false;
    }
    const std::string resolved = ResolveVirtualPath(pFile);
    return !resolved.empty() && vfs_.Exists(resolved);
}

Assimp::IOStream* AssimpVfsIOSystem::Open(const char* pFile, const char* pMode) {
    if (!pFile || *pFile == '\0' || IsWriteMode(pMode)) {
        return nullptr;
    }
    const std::string resolved = ResolveVirtualPath(pFile);
    if (resolved.empty()) {
        return nullptr;
    }
    auto bytes = vfs_.ReadBytes(resolved);
    if (!bytes) {
        return nullptr;
    }
    return new VfsIOStream(std::move(*bytes));
}

void AssimpVfsIOSystem::Close(Assimp::IOStream* pFile) {
    delete pFile;
}

} // namespace dequake::models
