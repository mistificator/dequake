#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dequake::util {

inline std::string_view SafeView(const char* s) noexcept {
    return s ? std::string_view(s) : std::string_view{};
}

inline void CopyTruncated(char* dst, std::size_t dst_size, std::string_view src) noexcept {
    if (!dst || dst_size == 0) {
        return;
    }
    const std::size_t n = std::min(src.size(), dst_size - 1U);
    if (n > 0) {
        std::memcpy(dst, src.data(), n);
    }
    dst[n] = '\0';
}

inline void CopyTruncated(char* dst, std::size_t dst_size, const char* src) noexcept {
    CopyTruncated(dst, dst_size, SafeView(src));
}

// Выделяет C-строку через std::malloc (для возврата через C-мосты с последующим std::free)
inline char* DuplicateCString(std::string_view sv, std::size_t* out_size = nullptr) noexcept {
    if (out_size) {
        *out_size = 0;
    }
    char* buf = static_cast<char*>(std::malloc(sv.size() + 1U));
    if (!buf) {
        return nullptr;
    }
    if (!sv.empty()) {
        std::memcpy(buf, sv.data(), sv.size());
    }
    buf[sv.size()] = '\0';
    if (out_size) {
        *out_size = sv.size();
    }
    return buf;
}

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

inline std::string ToUpperAscii(std::string_view sv) {
    std::string out(sv.size(), '\0');
    std::transform(sv.begin(), sv.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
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

// Очистка строки для безопасного вывода в Quake II SVC_LAYOUT
inline std::string SanitizeLayoutText(std::string_view raw, std::size_t max_chars) {
    std::string out;
    out.reserve(std::min(raw.size(), max_chars));
    for (unsigned char c : raw) {
        if (out.size() >= max_chars) {
            break;
        }
        if (c == '"' || c == '\\') {
            out.push_back('\'');
        } else if (c == '\r' || c == '\n' || c == '\t') {
            out.push_back(' ');
        } else if (c >= 32U && c < 127U) {
            out.push_back(static_cast<char>(c));
        } else if (c >= 128U) {
            out.push_back('?');
        }
    }
    return out;
}

// Перенос текста по ширине с поддержкой суженных первых строк (например, рядом с портретом)
inline std::vector<std::string> WrapLayoutText(
    std::string_view text,
    std::size_t first_lines_width,
    std::size_t first_lines_count,
    std::size_t normal_width,
    std::size_t max_lines) {
    std::vector<std::string> lines;
    std::string clean;
    clean.reserve(text.size());
    for (char c : text) {
        if (c != '\r') {
            clean.push_back(c);
        }
    }

    std::size_t pos = 0;
    while (pos < clean.size() && lines.size() < max_lines) {
        const std::size_t nl = clean.find('\n', pos);
        const std::size_t seg_end = (nl == std::string::npos) ? clean.size() : nl;
        std::string_view seg(clean.data() + pos, seg_end - pos);

        while (!seg.empty() && lines.size() < max_lines) {
            while (!seg.empty() && seg.front() == ' ') {
                seg.remove_prefix(1);
            }
            if (seg.empty()) {
                break;
            }
            const std::size_t width = (lines.size() < first_lines_count) ? first_lines_width : normal_width;
            if (seg.size() <= width) {
                lines.push_back(SanitizeLayoutText(seg, width));
                break;
            }
            std::size_t cut = width;
            const std::size_t sp = seg.rfind(' ', width);
            if (sp != std::string_view::npos && sp > 0) {
                cut = sp;
            }
            lines.push_back(SanitizeLayoutText(seg.substr(0, cut), width));
            seg.remove_prefix(cut);
        }

        if (nl == std::string::npos) {
            break;
        }
        pos = nl + 1U;
    }
    return lines;
}

inline std::vector<std::string> WrapPlainText(
    std::string_view text,
    std::size_t max_width,
    std::size_t max_lines) {
    return WrapLayoutText(text, max_width, max_lines, max_width, max_lines);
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

inline bool StartsWithIgnoreCase(std::string_view str, std::string_view prefix) noexcept {
    if (prefix.size() > str.size()) {
        return false;
    }
    return EqualsIgnoreCase(str.substr(0, prefix.size()), prefix);
}

inline bool ContainsIgnoreCase(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty() || needle.size() > haystack.size()) {
        return false;
    }
    const std::size_t limit = haystack.size() - needle.size();
    for (std::size_t i = 0; i <= limit; ++i) {
        if (EqualsIgnoreCase(haystack.substr(i, needle.size()), needle)) {
            return true;
        }
    }
    return false;
}

} // namespace dequake::util
