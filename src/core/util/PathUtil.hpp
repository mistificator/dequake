#pragma once

#include <cctype>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace dequake::util {

// Нормализация виртуального пути VFS: lowercase, разделитель '/', без ведущих/повторных/хвостовых '/'
inline std::string NormalizeVirtualPath(std::string_view raw_path) {
    std::string out;
    out.reserve(raw_path.size());

    bool prev_slash = false;
    for (unsigned char ch : raw_path) {
        const char c = (ch == '\\') ? '/' : static_cast<char>(std::tolower(ch));
        if (c == '/') {
            if (out.empty() || prev_slash) {
                continue;
            }
            prev_slash = true;
        } else {
            prev_slash = false;
        }
        out.push_back(c);
    }

    while (!out.empty() && out.back() == '/') {
        out.pop_back();
    }
    return out;
}

inline std::string EnsureTrailingSlash(std::string_view raw_path) {
    std::string s = NormalizeVirtualPath(raw_path);
    if (!s.empty()) {
        s.push_back('/');
    }
    return s;
}

// Возвращает каталог с завершающим разделителем (например, "players/male/" из "players/male/tris.md2")
inline std::string ParentDir(std::string_view path) {
    const std::size_t slash = path.find_last_of("/\\");
    if (slash == std::string_view::npos) {
        return {};
    }
    return std::string(path.substr(0, slash + 1));
}

inline std::string_view FileName(std::string_view path) noexcept {
    const std::size_t slash = path.find_last_of("/\\");
    return (slash == std::string_view::npos) ? path : path.substr(slash + 1);
}

inline std::string FileStem(std::string_view path) {
    const std::string_view file = FileName(path);
    const std::size_t dot = file.rfind('.');
    return std::string((dot == std::string_view::npos) ? file : file.substr(0, dot));
}

inline std::string PathToUtf8(const std::filesystem::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

inline std::filesystem::path PathFromUtf8(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

inline std::filesystem::path PathFromUtf8(const char* utf8) {
    return (utf8 && utf8[0] != '\0') ? PathFromUtf8(std::string_view(utf8)) : std::filesystem::path{};
}

inline bool IsExistingRegularFile(const std::filesystem::path& p) noexcept {
    std::error_code ec;
    return std::filesystem::exists(p, ec) && std::filesystem::is_regular_file(p, ec);
}

} // namespace dequake::util
