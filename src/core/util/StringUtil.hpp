#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dequake::util {

inline std::string_view TrimAscii(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return sv;
}

inline std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv.size(), '\0');
    std::transform(sv.begin(), sv.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

inline std::string ToLowerTrimmed(std::string_view sv) {
    return ToLowerAscii(TrimAscii(sv));
}

inline bool EqualsIgnoreCase(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

inline bool IsTrueFlag(std::string_view sv) noexcept {
    const std::string_view t = TrimAscii(sv);
    return EqualsIgnoreCase(t, "1") ||
           EqualsIgnoreCase(t, "true") ||
           EqualsIgnoreCase(t, "yes");
}

inline bool IsNoneSentinel(std::string_view sv) noexcept {
    const std::string_view t = TrimAscii(sv);
    return EqualsIgnoreCase(t, "none") || t == "-";
}

// Естественное сравнение строк без учёта регистра (t2 < t10)
inline bool NaturalLessIgnoreCase(std::string_view a, std::string_view b) noexcept {
    std::size_t ia = 0;
    std::size_t ib = 0;
    while (ia < a.size() && ib < b.size()) {
        const unsigned char ca = static_cast<unsigned char>(a[ia]);
        const unsigned char cb = static_cast<unsigned char>(b[ib]);
        if (std::isdigit(ca) && std::isdigit(cb)) {
            std::size_t ea = ia;
            while (ea < a.size() && std::isdigit(static_cast<unsigned char>(a[ea]))) ++ea;
            std::size_t eb = ib;
            while (eb < b.size() && std::isdigit(static_cast<unsigned char>(b[eb]))) ++eb;

            std::size_t za = ia;
            while (za + 1 < ea && a[za] == '0') ++za;
            std::size_t zb = ib;
            while (zb + 1 < eb && b[zb] == '0') ++zb;

            const std::size_t len_a = ea - za;
            const std::size_t len_b = eb - zb;
            if (len_a != len_b) {
                return len_a < len_b;
            }
            for (std::size_t k = 0; k < len_a; ++k) {
                if (a[za + k] != b[zb + k]) {
                    return a[za + k] < b[zb + k];
                }
            }
            ia = ea;
            ib = eb;
        } else {
            const int la = std::tolower(ca);
            const int lb = std::tolower(cb);
            if (la != lb) {
                return la < lb;
            }
            ++ia;
            ++ib;
        }
    }
    return a.size() < b.size();
}

inline void UpsertProperty(
    std::vector<std::pair<std::string, std::string>>& props,
    std::string_view key,
    std::string_view val) {
    for (auto& [k, v] : props) {
        if (EqualsIgnoreCase(k, key)) {
            k.assign(key.data(), key.size());
            v.assign(val.data(), val.size());
            return;
        }
    }
    props.emplace_back(std::string(key), std::string(val));
}

inline void EraseProperty(
    std::vector<std::pair<std::string, std::string>>& props,
    std::string_view key) {
    props.erase(
        std::remove_if(props.begin(), props.end(), [&](const auto& kv) {
            return EqualsIgnoreCase(kv.first, key);
        }),
        props.end());
}

} // namespace dequake::util