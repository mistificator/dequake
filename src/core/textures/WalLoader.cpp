#include "textures/WalLoader.hpp"

#include <cstring>

namespace dequake::textures {

namespace {

#pragma pack(push, 1)
struct RawWalHeader {
    char name[32];
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t offsets[4];
    char animname[32];
    std::int32_t flags;
    std::int32_t contents;
    std::int32_t value;
};
#pragma pack(pop)

static_assert(sizeof(RawWalHeader) == 100, "Unexpected Quake II WAL header size");

std::optional<RawWalHeader> ReadHeader(std::span<const std::byte> data) {
    if (data.size() < sizeof(RawWalHeader)) {
        return std::nullopt;
    }
    RawWalHeader h{};
    std::memcpy(&h, data.data(), sizeof(h));
    if (h.width == 0 || h.height == 0 || h.width > 4096 || h.height > 4096) {
        return std::nullopt;
    }
    return h;
}

} // namespace

std::optional<glm::vec2> WalLoader::ReadDimensions(std::span<const std::byte> wal_data) {
    const auto hdr = ReadHeader(wal_data);
    if (!hdr) {
        return std::nullopt;
    }
    return glm::vec2(static_cast<float>(hdr->width), static_cast<float>(hdr->height));
}

std::optional<RgbaImage> WalLoader::Decode(std::span<const std::byte> wal_data, const Palette& palette) {
    const auto hdr = ReadHeader(wal_data);
    if (!hdr) {
        return std::nullopt;
    }

    const std::size_t pixel_count = static_cast<std::size_t>(hdr->width) * hdr->height;
    const std::size_t mip0_offset = hdr->offsets[0];
    if (mip0_offset > wal_data.size() || pixel_count > wal_data.size() - mip0_offset) {
        return std::nullopt;
    }

    RgbaImage img;
    img.width = hdr->width;
    img.height = hdr->height;
    img.pixels.resize(pixel_count * 4);

    const std::byte* src = wal_data.data() + mip0_offset;
    for (std::size_t i = 0; i < pixel_count; ++i) {
        const auto idx = static_cast<std::uint8_t>(src[i]);
        const Rgb c = palette.Color(idx);
        img.pixels[i * 4 + 0] = c.r;
        img.pixels[i * 4 + 1] = c.g;
        img.pixels[i * 4 + 2] = c.b;
        img.pixels[i * 4 + 3] = 255;
    }

    return img;
}

} // namespace dequake::textures