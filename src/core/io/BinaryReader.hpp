#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace dequake::io {

class BinaryReader {
public:
    explicit BinaryReader(std::span<const std::byte> data) noexcept
        : data_(data) {}

    std::size_t Size() const noexcept { return data_.size(); }
    std::size_t Offset() const noexcept { return offset_; }
    std::size_t Remaining() const noexcept { return data_.size() - offset_; }

    void Seek(std::size_t pos) {
        if (pos > data_.size()) {
            throw std::out_of_range("BinaryReader::Seek out of bounds");
        }
        offset_ = pos;
    }

    BinaryReader SubReader(std::size_t offset, std::size_t length) const {
        if (offset > data_.size() || length > data_.size() - offset) {
            throw std::out_of_range("BinaryReader::SubReader range exceeds buffer size");
        }
        return BinaryReader(data_.subspan(offset, length));
    }

    template <typename T>
        requires std::is_trivially_copyable_v<T>
    T Read() {
        if (sizeof(T) > Remaining()) {
            throw std::out_of_range("BinaryReader::Read unexpected end of buffer");
        }
        T value{};
        std::memcpy(&value, data_.data() + offset_, sizeof(T));
        offset_ += sizeof(T);
        return value;
    }

    template <typename T>
        requires std::is_trivially_copyable_v<T>
    std::vector<T> ReadArray(std::size_t count) {
        if (count == 0) {
            return {};
        }
        if (count > Remaining() / sizeof(T)) {
            throw std::out_of_range("BinaryReader::ReadArray exceeds buffer bounds");
        }
        std::vector<T> out(count);
        const std::size_t bytes = count * sizeof(T);
        std::memcpy(out.data(), data_.data() + offset_, bytes);
        offset_ += bytes;
        return out;
    }

    std::string ReadString(std::size_t length) {
        if (length > Remaining()) {
            throw std::out_of_range("BinaryReader::ReadString exceeds buffer bounds");
        }
        const char* ptr = reinterpret_cast<const char*>(data_.data() + offset_);
        offset_ += length;
        return std::string(ptr, length);
    }

private:
    std::span<const std::byte> data_;
    std::size_t offset_ = 0;
};

} // namespace dequake::io