#pragma once

#include "util/StringUtil.hpp"

#include <charconv>
#include <locale>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

#include <glm/vec3.hpp>

namespace dequake::util {

inline std::optional<int> ParseInt(std::string_view sv) {
    std::istringstream iss{ std::string(sv) };
    iss.imbue(std::locale::classic());
    int v = 0;
    if (iss >> v) {
        return v;
    }
    return std::nullopt;
}

inline std::optional<int> ParseIntExact(std::string_view sv) noexcept {
    sv = TrimAscii(sv);
    if (sv.empty()) {
        return std::nullopt;
    }
    int v = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), v);
    if (ec == std::errc{} && ptr == sv.data() + sv.size()) {
        return v;
    }
    return std::nullopt;
}

inline std::optional<float> ParseFloat(std::string_view sv) {
    std::istringstream iss{ std::string(sv) };
    iss.imbue(std::locale::classic());
    float v = 0.0f;
    if (iss >> v) {
        return v;
    }
    return std::nullopt;
}

inline std::optional<glm::vec3> ParseVec3(std::string_view sv) {
    std::istringstream iss{ std::string(sv) };
    iss.imbue(std::locale::classic());
    glm::vec3 v{ 0.0f };
    if (iss >> v.x >> v.y >> v.z) {
        return v;
    }
    return std::nullopt;
}

inline std::optional<int> ParseBrushModelIndex(std::string_view sv) {
    sv = TrimAscii(sv);
    if (sv.size() < 2 || sv.front() != '*') {
        return std::nullopt;
    }
    const auto idx = ParseInt(sv.substr(1));
    if (idx && *idx > 0) {
        return idx;
    }
    return std::nullopt;
}

} // namespace dequake::util
